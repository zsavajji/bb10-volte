# Only in the -debug package. Records the LTE bearer (ESM) messages with the phone's own modem logger, to see whether
# the network asks for a voice channel during a call and what the modem answers. Run as "cat this | sh -s <command>".
#   start <data folder>      from start.sh, before the daemon
#   report <ims_manager>     prints the messages, from volte-debug.sh; recording goes on afterwards
#   stop
# The mask (tools/make_esm_mask.py) adds only some receiver readings as filler: no texts, SIM identity or location. The
# log itself never leaves the phone, only the printed messages do.
# No function may be called stop: the phone's shell has an alias of that name.
PATH=/proc/boot:/bin:/usr/bin:/sbin:/usr/sbin:/base/bin; export PATH
PPS=/pps/services/radioctrl/modem0/diag/qxdmlogger
LOGS=/var/log/radio
MASK=volte_esm
ERR=/var/tmp/volte-qxdmlogger.err

field() { sed -n "s/^$1:://p" "$PPS"; }

end_capture() {
    [ "$(field IsEnabled)" = 1 ] && echo "IsEnabled::0" >> "$PPS" && sleep 3
    slay -f qxdmlogger-msm8960 > /dev/null 2>&1
    rm -f "$LOGS"/ondev_*.qmdl "$LOGS"/archive/ondev_*.qmdl "$LOGS/user_masks/$MASK.qcfg" \
        /var/etc/ondevice_diag/Diag.cfg /var/etc/ondevice_diag/Diag.lnk
}

running() { pidin arg | grep -q '[q]xdmlogger-msm8960'; }

# One line for the install log: why the logger is not recording. Unquoted, the lines join with spaces (no tr here).
why() {
    echo "$(sed -n 's/^modelname:://p' /pps/services/deviceproperties), on rc $rc,"\
        "logger running $(pidin arg | grep -c '[q]xdmlogger-msm8960'), its output:" $(cat "$ERR" 2>&1) "--"\
        $(ls /var/log/*qxdm* 2>/dev/null)\
        $(ls -ld "$LOGS/user_masks" "$LOGS/user_masks/$MASK.qcfg" 2>&1)\
        $(grep -e '^Index_' -e '^Mask' -e '^Result' -e '^Status' "$PPS")
}

begin_capture() {
    end_capture
    mkdir -p "$LOGS/user_masks" && cp "$1/$MASK.qcfg" "$LOGS/user_masks/" || return 1
    chmod 755 "$LOGS/user_masks"
    chmod 644 "$LOGS/user_masks/$MASK.qcfg"
    # -d: the logger prints its errors, kept for the install log. On one MSM8960 phone it exited at once as its own
    # user (on rc 0, not running 20 s later): then it gets one more try as root.
    on -d /base/bin/qxdmlogger-msm8960 -d -U 391:0,25,31,1001 < /dev/null > "$ERR" 2>&1
    rc=$?
    sleep 3
    if ! running; then
        rc="$rc, exited as user 391, as root:"
        on -d /base/bin/qxdmlogger-msm8960 -d < /dev/null >> "$ERR" 2>&1
        rc="$rc $?"
    fi
    # A slow logger misses early requests, and the object keeps the list of an earlier run: the list is read only once
    # the logger has answered the request (it sets MaskList back to 0). On failure the reason goes to the log.
    index= waited=0
    while [ -z "$index" ] && [ "$waited" -lt 20 ]; do
        sleep 2
        waited=$((waited + 3))
        echo "MaskList::1" >> "$PPS"
        sleep 1
        [ "$(field MaskList)" = 0 ] && index=$(sed -n "s/^Index_\([0-9]*\)::$MASK.*/\1/p" "$PPS")
    done
    [ -n "$index" ] || { echo "mask not listed after $waited s: $(why)"; return 1; }
    echo "MaskIndex::$index" >> "$PPS"
    sleep 2
    # Never record with one of the stock masks: they hold texts, SIM identity and location.
    case $(field MaskName) in "$MASK"*) ;; *) echo "mask not loaded: $(why)"; return 1 ;; esac
    echo "IsEnabled::1" >> "$PPS"
    sleep 2
    [ "$(field Status)" = Enabled ] || { echo "not enabled: $(why)"; return 1; }
}

print_report() {
    echo "report $(date) (the modem's clock can be a second or so behind)"
    grep -E '^(Status|IsEnabled|MaskName|LogName|Stats|TotalLogSz):' "$PPS"
    # The logger writes whole 128 KB blocks and drops the last one when it stops. Two more written means everything
    # from before this report is on disk. An idle phone takes 15 to 20 s for each.
    blocks=0 waited=0 before=$(ls -l "$LOGS" | grep ondev_)
    while [ "$blocks" -lt 2 ] && [ "$waited" -lt 90 ]; do
        sleep 2
        waited=$((waited + 2))
        now=$(ls -l "$LOGS" | grep ondev_)
        [ "$now" = "$before" ] || { blocks=$((blocks + 1)); before=$now; }
    done
    [ "$blocks" = 2 ] && echo "complete (waited $waited s)" || echo "INCOMPLETE: the last messages may be missing"
    # Turning it off moves the log to archive.
    echo "IsEnabled::0" >> "$PPS"
    sleep 3
    if ls "$LOGS"/archive/ondev_*.qmdl > /dev/null 2>&1; then
        "$1" --modem-log "$LOGS"/archive/ondev_*.qmdl 2>&1
    else
        echo "-- no bearer messages recorded"
    fi
    case $(field MaskName) in "$MASK"*) echo "IsEnabled::1" >> "$PPS" ;; esac
}

case $1 in
start) begin_capture "$2" && echo "recording" || { echo "not recording"; end_capture; } ;;
report) print_report "$2" ;;
stop) end_capture ;;
esac
