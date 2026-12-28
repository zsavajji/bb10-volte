#!/bin/sh
# Runs pkg/init/start.sh against a fake phone in a temp folder. No phone needed.
#   sh tests/test_start.sh       or: SH=ksh sh tests/test_start.sh

SH=${SH:-sh}
SCRIPT=$(dirname "$0")/../pkg/init/start.sh
R=$(mktemp -d)
FAILS=0
INIT=$R/addon/init

check() {
    if eval "$2"; then
        echo "ok   $1"
    else
        echo "FAIL $1"
        FAILS=$((FAILS + 1))
    fi
}

mkdir -p "$INIT" "$R/bin"
sed "s#/var/log/#$R/#; s#/proc/boot/pathtrust#$R/bin/pathtrust#; s#/radio/bin/#$R/radio/bin/#g" "$SCRIPT" > "$INIT/start.sh"
echo 'Package-Version: new' > "$R/addon/MANIFEST"

# A stub that ignores SIGTERM stands in for a daemon that won't stop.
cat > "$R/bin/pidin" <<EOF
#!/bin/sh
kill -0 "\$(cat "$R/daemon.pid")" 2>/dev/null && echo "\$(cat "$R/daemon.pid") $INIT/ims_manager -a enable"
echo "99 /bin/not_ims_manager_tool"
EOF
printf '#!/bin/sh\necho "$@" > %s/on-args\n' "$R" > "$R/bin/on"
printf '#!/bin/sh\necho "$1" > %s/trusted\n' "$R" > "$R/bin/pathtrust"
chmod +x "$R/bin/"*
PATH=$R/bin:$PATH

reset() {
    rm -f "$R/on-args" "$R/trusted" "$R/installer.log" "$R/daemon.pid"
    echo old > "$INIT/ims_manager"
    echo new > "$INIT/ims_manager.new"
}

start_daemon() {
    ( sleep 300 >/dev/null 2>&1 & echo $! > "$R/daemon.pid" )
}

echo "--- update with the daemon running"
reset
start_daemon
touch "$INIT/version-old" "$INIT/version-new"
"$SH" "$INIT/start.sh"; rc=$?
check "exits 0" '[ "$rc" = 0 ]'
check "old daemon stopped" '! kill -0 "$(cat "$R/daemon.pid")" 2>/dev/null'
check "new binary in place" 'grep -q new "$INIT/ims_manager"'
check ".new removed" '[ ! -e "$INIT/ims_manager.new" ]'
check "trusted" 'grep -qx "!$INIT/ims_manager" "$R/trusted"'
check "logs the version" 'grep -q "UPDATED: Package-Version: new" "$R/installer.log"'
check "starts the daemon" 'grep -q "$INIT/ims_manager -a enable -r$" "$R/on-args"'
check "old version file removed" '[ ! -e "$INIT/version-old" ]'
check "current version file kept" '[ -e "$INIT/version-new" ]'

echo "--- boot, nothing to update"
reset
rm "$INIT/ims_manager.new"
"$SH" "$INIT/start.sh"; rc=$?
check "exits 0" '[ "$rc" = 0 ]'
check "binary untouched" 'grep -q old "$INIT/ims_manager"'
check "trusted" 'grep -qx "!$INIT/ims_manager" "$R/trusted"'
check "starts the daemon, without -r" 'grep -q "$INIT/ims_manager -a enable$" "$R/on-args"'

echo "--- the system refuses the binary's inode"
reset
rm "$INIT/ims_manager.new"
cat > "$R/bin/on" <<EOF
#!/bin/sh
[ "\$(ls -i "$INIT/ims_manager" | awk '{print \$1}')" = "\$(cat "$R/refused")" ] && exit 1
echo "\$@" > "$R/on-args"
EOF
ls -i "$INIT/ims_manager" | awk '{print $1}' > "$R/refused"
"$SH" "$INIT/start.sh"
check "starts from a copy" 'grep -q "$INIT/ims_manager -a enable$" "$R/on-args"'
check "same content, no copy left" 'grep -q old "$INIT/ims_manager" && [ ! -e "$INIT/ims_manager.copy" ]'
check "no failure logged" '! grep -q START_FAILED "$R/installer.log" 2>/dev/null'
rm -f "$R/on-args"
printf '#!/bin/sh\nexit 1\n' > "$R/bin/on"
"$SH" "$INIT/start.sh"
check "a start that keeps failing is logged" 'grep -q "START_FAILED: reboot" "$R/installer.log"'

echo "--- modem and IKE capture, only in a -debug package"
printf '#!/bin/sh\necho "$@" > %s/on-args\n' "$R" > "$R/bin/on"
mkdir -p "$R/addon/data"
echo "echo \"\$1\" >> $R/capture; echo recording" > "$R/addon/data/modem-capture.sh"
echo "echo \"\$1\" >> $R/ike; echo recording IKE" > "$R/addon/data/ike-capture.sh"
touch "$R/addon/data/volte_esm.qcfg" "$R/addon/data/iked-verbose" "$R/addon/data/default-fgi-all"
reset
rm "$INIT/ims_manager.new"
echo 'Package-Version: new-debug' > "$R/addon/MANIFEST"
"$SH" "$INIT/start.sh"
check "started and logged" '[ "$(cat "$R/capture")" = start ] && grep -q "MODEM_CAPTURE: recording$" "$R/installer.log"'
check "IKE capture started and logged" '[ "$(cat "$R/ike")" = start ] && grep -q "IKE_CAPTURE: recording IKE$" "$R/installer.log"'
check "the daemon starts too" 'grep -q "$INIT/ims_manager -a enable$" "$R/on-args"'
check "the iked-verbose switch stays" '[ -e "$R/addon/data/iked-verbose" ]'
check "the LTE feature bits switch stays" '[ -e "$R/addon/data/default-fgi-all" ]'
# 3.0.0-17-debug to -20-debug: the capture never returned and the daemon was never started.
echo "[ -e \"$R/on-args\" ] && echo daemon first" > "$R/addon/data/ike-capture.sh"
rm -f "$R/on-args"
"$SH" "$INIT/start.sh"
check "the daemon is started before the IKE capture" 'grep -q "IKE_CAPTURE: daemon first$" "$R/installer.log"'
echo "echo \"\$1\" >> $R/ike" > "$R/addon/data/ike-capture.sh"
echo 'Package-Version: newer' > "$R/addon/MANIFEST"
rm -f "$R/on-args"
"$SH" "$INIT/start.sh"
check "a normal package stops it" '[ "$(tail -n 1 "$R/capture")" = stop ]'
check "and removes it" '[ ! -e "$R/addon/data/modem-capture.sh" ] && [ ! -e "$R/addon/data/volte_esm.qcfg" ]'
check "a normal package stops the IKE capture" '[ "$(tail -n 1 "$R/ike")" = stop ]'
check "and removes it" '[ ! -e "$R/addon/data/ike-capture.sh" ]'
check "the daemon still starts" 'grep -q "$INIT/ims_manager -a enable$" "$R/on-args"'
check "a normal package removes the iked-verbose switch" '[ ! -e "$R/addon/data/iked-verbose" ]'
check "but keeps the LTE feature bits switch, which every package ships" '[ -e "$R/addon/data/default-fgi-all" ]'
touch "$R/addon/data/iked-verbose"
"$SH" "$INIT/start.sh"
check "even with no capture script left" '[ ! -e "$R/addon/data/iked-verbose" ]'

echo "--- the patched radio of 3.1.3-6 to 3.1.3-9 goes"
mkdir -p "$R/radio/bin"
sms_leftovers() {
    for f in init/qct_rrm_sms_debug init/qct_rrm_sms_debug.owned init/qct_rrm_sms_debug.pid data/sms-timeout.sh \
        data/sms-timeout.patch data/sms-timeout.version; do
        echo patched > "$R/addon/$f"
    done
}
no_sms_leftovers() { [ -z "$(ls "$R/addon/init" "$R/addon/data" | grep -e qct_rrm -e sms-timeout)" ]; }
sms_leftovers
echo stock > "$R/radio/bin/qct_rrm"
"$SH" "$INIT/start.sh"
check "after a reboot: files gone, system file kept" 'no_sms_leftovers && [ "$(cat "$R/radio/bin/qct_rrm")" = stock ]'
sms_leftovers
echo patched > "$R/radio/bin/qct_rrm"
"$SH" "$INIT/start.sh"
check "still linked: the link goes too" 'no_sms_leftovers && [ ! -e "$R/radio/bin/qct_rrm" ]'
check "logged" 'grep -q "SMS_RADIO_PATCH: removed" "$R/installer.log"'

echo "--- low-log, only in a -slim package"
echo on > "$R/addon/data/low-log"
echo 'Package-Version: new-slim' > "$R/addon/MANIFEST"
"$SH" "$INIT/start.sh"
check "a slim package keeps it" '[ -e "$R/addon/data/low-log" ]'
echo 'Package-Version: newer' > "$R/addon/MANIFEST"
"$SH" "$INIT/start.sh"
check "a normal package removes it" '[ ! -e "$R/addon/data/low-log" ]'

rm -rf "$R"
[ "$FAILS" = 0 ] && echo "all passed" || { echo "$FAILS failed"; exit 1; }
