#!/bin/sh
# Runs volte-debug.sh's snapshot mode against fakes of the phone's commands. Needs GNU sed, like test_scrub.sh.
#   sh tests/test_snapshot.sh
sed --version 2>/dev/null | grep -q GNU || { echo "SKIPPED: snapshot test needs GNU sed"; exit 0; }
R=$(mktemp -d)
trap 'rm -rf "$R"; rm -f /var/tmp/.volte-snap-999999.*' EXIT
mkdir "$R/bin" "$R/snaps"
fake() { echo "#!/bin/sh" > "$R/bin/$1"; cat >> "$R/bin/$1"; chmod +x "$R/bin/$1"; }
fake slog2info <<'F'
echo "iked: ASP [10] - gateway assigned [2403:9800:3182:a327::1] args $*"
echo "ims_rrm: imsi=222010000000017"
F
fake ifconfig <<'F'
[ "$1" = -l ] && echo "lo0 ipsec2" || echo "alias0: flags=1<UP>"
F
fake netstat <<'F'
echo "tcp6 0 0 2403:9800:3087:6.18385 2403:9800:30:132.5060 SYN_SENT"
F
fake setkey </dev/null
fake tcpdump <<'F'
echo "IP6 one packet"; exec sleep 60
F
sed "s|^SNAPS=.*|SNAPS=$R/snaps|" "$(dirname "$0")/../volte-debug.sh" > "$R/script"
FAILS=0
check() { if eval "$2"; then :; else echo "FAIL $1"; FAILS=1; fi; }

for i in 01 02 03 04 05 06 07 08 09 10 11 12 13; do echo old > "$R/snaps/snap-20200101-0000$i-x.txt"; done
echo 999999 > /var/tmp/.volte-snap-999999.pid; echo raw > /var/tmp/.volte-snap-999999.slog # cut off by a reboot
start=$(date +%s)
cat "$R/script" | PATH=$R/bin:$PATH sh -s snap stalled-on-tunnel
check "returns before the capture ends" '[ $(($(date +%s) - start)) -lt 5 ]'
check "removes what a reboot left" '[ ! -e /var/tmp/.volte-snap-999999.slog ]'
check "raw logs are readable by root only" '[ -z "$(find /var/tmp -maxdepth 1 -name ".volte-snap-*" -perm /077)" ]'
sleep 14
f=$(ls "$R"/snaps/snap-2*-stalled-on-tunnel.txt)
check "one file named after the reason" '[ -f "$f" ]'
check "keeps 12, the newest" '[ "$(ls "$R/snaps" | wc -l)" -eq 12 ] && [ ! -e "$R/snaps/snap-20200101-000002-x.txt" ]'
check "scrubbed" '! grep -q 222010000000017 "$f"'
for want in "=== stalled-on-tunnel" "gateway assigned .2403:9800:3182:a327::1" "ims_rrm: imsi=<hidden>" "SYN_SENT" \
    "10 s on ipsec2" "IP6 one packet" "bb10_volte,ims_rrm"; do
    check "has $want" 'grep -q "$want" "$f"'
done
check "no raw file stays" '[ -z "$(ls /var/tmp/.volte-snap-* 2>/dev/null)" ]'
[ "$FAILS" = 0 ] && echo "test_snapshot: OK"
exit $FAILS
