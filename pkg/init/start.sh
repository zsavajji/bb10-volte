#!/bin/sh
SCRIPT_DIR=$(cd "$(dirname "$0")" && pwd)
BIN=$SCRIPT_DIR/ims_manager
LOG=/var/log/installer.log
REFRESH=

# Only there so the installer prints the version (see the Makefile); older installs leave theirs.
VER=$(sed -n 's/^Package-Version: *//p' "$SCRIPT_DIR/../MANIFEST")
for f in "$SCRIPT_DIR"/version-*; do
    [ "$f" = "$SCRIPT_DIR/version-$VER" ] || rm -f "$f"
done

# The -debug package also records the modem's bearer messages. A normal package installed over it ends that.
# Read from stdin, as the system refuses to run an untrusted script by path.
modem_capture() {
    capture=$SCRIPT_DIR/../data/modem-capture.sh
    [ -f "$capture" ] || return 0
    case $VER in
    *-debug)
        echo "$(date '+%Y-%m-%d %H:%M:%S') [BBE] MODEM_CAPTURE: $(cat "$capture" | sh -s start "$SCRIPT_DIR/../data" 2>&1)" >> "$LOG"
        ;;
    *)
        cat "$capture" | sh -s stop > /dev/null 2>&1
        rm -f "$capture" "$SCRIPT_DIR/../data/volte_esm.qcfg"
        ;;
    esac
}

daemon_pids() {
    pidin arg 2>/dev/null | grep '[i]ms_manager' | while read -r pid prog rest; do
        case $prog in ims_manager|*/ims_manager) echo "$pid" ;; esac
    done
}

# kill returns before the daemon has exited, and it may take 15 s to stop ims_rrm.
wait_for_daemons() {
    waited=0
    while [ -n "$(daemon_pids)" ]; do
        [ "$waited" -ge "$1" ] && return 1
        sleep 1
        waited=$((waited + 1))
    done
    return 0
}

# The installer can't replace a running binary: it keeps the old one and still reports success.
# So the package also carries the daemon as ims_manager.new, which it can always write, and the
# installer runs this script once the files are copied.
if [ -f "$BIN.new" ]; then
    pids=$(daemon_pids)
    if [ -n "$pids" ]; then
        kill $pids
        if ! wait_for_daemons 20; then
            kill -9 $(daemon_pids) 2>/dev/null
            wait_for_daemons 5
        fi
    fi
    if [ -n "$(daemon_pids)" ]; then
        echo "$(date '+%Y-%m-%d %H:%M:%S') [BBE] UPDATE_FAILED: old daemon still running, reboot" >> "$LOG"
        exit 1
    fi
    if mv -f "$BIN.new" "$BIN"; then
        # A new build may write different settings or patch bytes. -r applies them even when IMS
        # is already registered, so an update needs no reboot.
        REFRESH=-r
        # Rogers network test (3.0.0-4): TBayTel's ims PDN as on Rogers' own profile, IPv4v6 without the IMS
        # signalling flag. Older packages shipped these switches, and the installer never deletes a data file.
        rm -f "$SCRIPT_DIR/../data/ims-ipv6-778" "$SCRIPT_DIR/../data/ims-signalling-778"
        echo "$(date '+%Y-%m-%d %H:%M:%S') [BBE] UPDATED: $(grep '^Package-Version' "$SCRIPT_DIR/../MANIFEST")" >> "$LOG"
    else
        echo "$(date '+%Y-%m-%d %H:%M:%S') [BBE] UPDATE_FAILED: could not move the new binary" >> "$LOG"
    fi
fi

modem_capture

# Trust is on the inode and a moved file doesn't keep it, so trust it on every start, boot included.
# The daemon does the same for its ims_rrm copy.
# Detached from whoever ran this script (boot, a terminal, the VoLTE Domain app): -t gives a new
# session with pid 1 as parent and no stdio of theirs, so the daemon never writes to a pipe whose
# reader has gone. The daemon itself closes any other descriptors it inherited and, when started
# from an app (the VoLTE Domain installer), takes a new appid, so closing that app can't end it.
launch() {
    /proc/boot/pathtrust "!$BIN"
    on -d -t /dev/null "$BIN" -a enable $REFRESH
}

# Until a reboot the system refuses an inode it once refused, trusted or not, and a new file can get
# the inode of a deleted one. A copy made while the file is still there gets another inode.
if ! launch; then
    cp -p "$BIN" "$BIN.copy" && mv -f "$BIN.copy" "$BIN"
    launch || echo "$(date '+%Y-%m-%d %H:%M:%S') [BBE] START_FAILED: reboot" >> "$LOG"
fi
