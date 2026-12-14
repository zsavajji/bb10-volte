#!/bin/sh
# Collects VoLTE diagnostics into one folder. Writes nothing else on the phone.
# Run as root, soon after the failure and BEFORE rebooting: a reboot can wipe /var/tmp.
#   cat volte-debug.sh | sh
#   (not "sh volte-debug.sh": the shell refuses script files on untrusted paths)
#   Another output folder: cat volte-debug.sh | sh -s /path/to/folder
#
# Only named logs and fields are kept, then scrubbed of personal data: Wi-Fi, location,
# messages and other apps' logs are never collected. IP addresses stay, for route debugging.

OUT=${1:-/accounts/1000/shared/documents/volte-debug}
mkdir -p "$OUT" || { echo "Cannot create $OUT"; exit 1; }

# The phone's sed has -r but not -E. Avoid single quotes inside these patterns.
scrub() {
    sed -r \
        -e 's/(Authorization|WWW-Authenticate|Proxy-Authenticate|Authentication-Info)[ ]*:.*/\1: <hidden>/Ig' \
        -e 's/\b(nonce|cnonce|response|opaque|auts|rand|autn|ck|ik|res|kc)[ ]*=[ ]*("[^"]*"|[^ ,;]*)/\1=<hidden>/Ig' \
        -e 's/\b(username|password|passwd|pwd|secret|token|localid|localpsk|gwpsk)"?[ ]*[=: ][ ]*("[^"]*"|[^ ,;]*)/\1=<hidden>/Ig' \
        -e 's/\b(imsi|imei|imeisv|meid|iccid|msisdn|impi|impu|mdn)\b"?[ ]*[=:[][ ]*"?[^ ,;"<>]+/\1=<hidden>/Ig' \
        -e 's/\b(utran-cell-id-3gpp|i-wlan-node-id|lte_cell_id|cell_?id|cell_identity|lac|tac)"?[ ]*[=:][ ]*"?[0-9a-fx]+/\1=<hidden>/Ig' \
        -e 's/(tacLac|cellId)[ ]+[0-9]+/\1 <hidden>/g' \
        -e 's/(call to ).*( changes state)/\1<hidden>\2/g' \
        -e 's/(RP-[A-Z]+|[RT]X Text)[ ]*:.*/\1: <hidden>/g' \
        -e 's/(Addr\[[^]]*\]=|asciiToDtmf: \[[^]]*\]:).*/\1 <hidden>/g' \
        -e 's/(urn:gsma:imei:|urn:uuid:)[^ ;">]+/\1<hidden>/Ig' \
        -e 's/"[^"]*"[ ]*<(sips?|tel):/"<hidden>" <\1:/Ig' \
        -e 's/\b(From|To|Contact|P-Asserted-Identity|P-Preferred-Identity|P-Called-Party-ID|Referred-By|Refer-To|Remote-Party-ID|Diversion|History-Info)[ ]*:[ ]*[^<" ][^<"]*<(sips?|tel):/\1: <hidden> <\2:/Ig' \
        -e 's/\btel:[^ ;">]+/tel:<hidden>/Ig' \
        -e 's/[+0-9]*\*{3,}[0-9]*/<hidden>/g' \
        -e 's/[A-Za-z0-9._%+*;=-]+@/<hidden>@/g' \
        -e 's/\b[0-9a-fA-F]{8}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{12}\b/<uuid>/g' \
        -e 's/(^|[^0-9A-Fa-f:])[0-9A-Fa-f]{2}(:[0-9A-Fa-f]{2}){5}([^0-9A-Fa-f:]|$)/\1<mac>\3/g' \
        -e 's/(^|[^0-9A-Fa-f:])[0-9A-Fa-f]{2}(:[0-9A-Fa-f]{2}){5}([^0-9A-Fa-f:]|$)/\1<mac>\3/g' \
        -e 's/[0-9A-Fa-f]{1,4}:[0-9A-Fa-f]{0,2}ff:fe[0-9A-Fa-f]{2}:[0-9A-Fa-f]{1,4}/<eui64>/Ig' \
        -e 's/\b[0-9A-Fa-f]{16,}\b/<hex>/g' \
        -e 's/[0-9]{8}-[0-9]{6}-[0-9]{1,2}/<num>/g' \
        -e 's/\+?[0-9]{9,}/<num>/g' \
        -e 's/\+[0-9]{6,}/<num>/g'
}

# Both always overwrite, so a source that has gone missing can't leave an old copy behind.
save() { cat "$1" 2>&1 | scrub > "$OUT/$2"; }

# Keeps only the named PPS attributes.
save_fields() {
    cat "$1" 2>&1 | grep -E "^(\[n\])?($2):|No such file|Permission denied" | scrub > "$OUT/$3"
}

echo "Collecting into $OUT ..."

# This log is shared with other addons, so keep only this addon's lines.
cat /var/log/installer.log 2>&1 |
    grep -E '\[BBE\]|/addons/volte|did not exit|Installation completed|No such file' |
    scrub > "$OUT/installer.log"

save /var/run/bb10_volte_stats.txt stats.txt
save /accounts/1000/shared/documents/volte-domain.status app-status.txt

for name in provider natt ims-start dca-enable route; do
    save "/var/tmp/bb10-volte/$name.log" "$name.log"
done

save_fields /pps/services/ims/status_public \
    'SMS_Format|WiFiCalling_enabled|allowVoLteProvisioning|default_ran|default_sys|deviceConfig|profiles|rcse_local_caps|reason|roaming|status|version' \
    pps-ims-status_public.txt
save_fields /pps/services/cellular/radioctrl/status_public \
    'active_bands|band_capability|cell_search_status|network_service|network_technology|power_status|provider_capability|radio_device_info' \
    pps-radioctrl-status_public.txt
save_fields /pps/services/cellular/uicc/card0/status_private \
    'uicc_state|uicc_type|sap_state|mep_lock_state|hplmn|gid1' \
    pps-uicc-status_private.txt
save_fields /pps/services/carriermanager/status_private \
    'true_home_carrier|defaultPreloadedConfigFile' \
    pps-carriermanager-status_private.txt
save_fields /pps/services/cds/cnice/status_persistent \
    'data_service_mode|data_roaming_mode|autodata|cdsc_xml|payment_profile_data_signature|payment_profile_determination_type' \
    pps-cnice-status_persistent.txt
save_fields /pps/services/phone/public/status \
    'phone_state|phone_active' \
    pps-phone-status.txt

{
    date
    uname -a
    echo "--- processes"
    pidin arg | grep -E '[i]ms_manager|[i]ms_rrm'
    echo "--- ims_rrm threads"
    pidin -p ims_rrm
    echo "--- all processes (to name the pids in Blocked)"
    pidin -f an
    echo "--- /var/tmp/bb10-volte"
    ls -l /var/tmp/bb10-volte
    # Names and times only: a core from io-pkt or ims_rrm dates a crash that a reboot wiped from slog.
    echo "--- core dumps"
    ls -l /var/log/*.core
} 2>&1 | scrub > "$OUT/system.txt"

# Sockets on SIP ports only (ims_rrm's 500xx sec-agree ports, 5060-5069, the P-CSCF's 9900/9950): which one still holds a
# port ims_rrm cannot bind ("Bind failed ... :50003"). Other ports stay out: they are other apps' connections. BB10's
# netstat has no -p and cuts long IPv6 addresses; the port stays visible.
{
    echo "--- sip sockets $(date)"
    netstat -an | grep -E '\.(500[0-9][0-9]|506[0-9]|99[05]0) '
} 2>&1 | scrub > "$OUT/sockets.txt"

# What keeps the CPU busy (a warm phone): each process's CPU time, twice 10 s apart, to diff. BB10 has no top.
# procnto's share includes the idle threads (one per core).
{
    echo "--- times 1 $(date)"
    pidin times
    sleep 10
    echo "--- times 2 $(date)"
    pidin times
} 2>&1 | scrub > "$OUT/cpu.txt"

# The addon's folder is only known from the running daemon's path.
daemon=
for word in $(pidin arg 2>/dev/null | grep '[i]ms_manager'); do
    case $word in */ims_manager) daemon=$word ;; esac
done

if [ -n "$daemon" ]; then
    addon=${daemon%/*}/..
    {
        ls -l "$daemon"
        echo "--- MANIFEST"
        cat "$addon/MANIFEST"
        echo "--- data"
        ls -l "$addon/data"
        echo "--- init"
        ls -l "$addon/init"
    } > "$OUT/addon.txt" 2>&1
    # Every profile the daemon may edit (the ePDG block goes into hand-written ones too) and the ePDG gateways from DNS.
    for xml in "$addon"/data/carrier-*-volte.xml "$addon"/data/epdg-gw-*; do
        [ -f "$xml" ] && save "$xml" "${xml##*/}"
    done
else
    echo "ims_manager not found: it is not running, or this was not run as root." > "$OUT/addon.txt"
fi

# Wi-Fi calling: interfaces, routes and IPsec state as they are now. The SA dump loses its key lines.
{
    echo "--- ifconfig"
    ifconfig -a
    echo "--- IPv6 routes"
    netstat -rn -f inet6
    echo "--- IPsec policies"
    setkey -DP
    echo "--- IPsec SAs (keys removed)"
    setkey -D | sed -r '/^[[:space:]]*[AE]:/d; /^[[:space:]]*([0-9a-f]{8} ?)+[[:space:]]*$/d'
} 2>&1 | scrub > "$OUT/network.txt"

# 20 s of packet headers (no payload) inside each IPsec interface and of the tunnel itself on Wi-Fi: shows
# whether the protected REGISTER leaves, its size, and whether anything comes back. tcpdump flushes only
# when it is stopped, so it runs in the background and is killed.
pids=
for ifc in $(ifconfig -l); do
    case $ifc in
    ipsec*) tcpdump -n -q -l -s 96 -c 400 -i "$ifc" > "$OUT/.tcpdump-$ifc" 2>&1 & pids="$pids $!" ;;
    bcm0) tcpdump -n -q -l -s 96 -c 400 -i bcm0 udp port 500 or udp port 4500 > "$OUT/.tcpdump-$ifc" 2>&1 & pids="$pids $!" ;;
    esac
done
# Protocol counters before and after the capture: the IPsec ones (no SA, bad authentication, blocked by policy)
# that rise in between say why a packet was dropped.
netstat -s 2>&1 | scrub > "$OUT/netstat-before.txt"
if [ -n "$pids" ]; then
    sleep 20
    kill $pids 2>/dev/null
    sleep 1
    for raw in "$OUT"/.tcpdump-*; do
        [ -f "$raw" ] && save "$raw" "tcpdump-${raw##*/.tcpdump-}.txt" && rm -f "$raw"
    done
fi
netstat -s 2>&1 | scrub > "$OUT/netstat-after.txt"

slog2info -b bb10_volte,ims_rrm,ims_rrm_if,qct_rrm,cellular_control,carrier_mgr,rovemgr,vpn_pps,iked 2>&1 |
    scrub > "$OUT/slog2info.txt"

# Files are owned by root; this lets the normal user read and delete them.
chmod -R g+rwX "$OUT"

echo "Done. Personal data is filtered out, but the filter can miss things:"
echo "skim the files before sharing them."
