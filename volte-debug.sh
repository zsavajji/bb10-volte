#!/bin/sh
# Collects VoLTE diagnostics into one folder. Writes nothing else on the phone.
# Run as root, soon after the failure and BEFORE rebooting: a reboot can wipe /var/tmp.
#   cat volte-debug.sh | sh
#   (not "sh volte-debug.sh": the shell refuses script files on untrusted paths)
#   Another output folder: cat volte-debug.sh | sh -s /path/to/folder
#
# Only named logs and fields are kept, then scrubbed of personal data: Wi-Fi, location,
# messages and other apps' logs are never collected. IP addresses stay, for route debugging.
#
# The daemon also runs it as "sh -s snap <reason>" around ePDG tunnel changes and when IMS drops: one scrubbed file
# per moment in $SNAPS, kept over a reboot and added to the next bundle.

SNAPS=/var/log/bb10-volte-snaps
SNAPS_KEPT=12
SLOG_BUFFERS=bb10_volte,ims_rrm,ims_rrm_if,qct_rrm,cellular_control,carrier_mgr,rovemgr,vpn_pps,iked

# The phone's sed has -r but not -E. Avoid single quotes inside these patterns.
# SIP login headers keep the challenge and the answer, which are good for one login: they show why a network refuses
# one. The user name (the IMSI) and the keys go. Dashes keep the answers clear of the long hex and number rules.
# Hex dumps: runs of 6+ ASCII-digit bytes (the IMSI) and of 16+ bytes (keys) go. Rows of the IKE toolkit's dumps in
# iked's log (debug package: "* 0010 30 32 ...", up to 16 bytes, then the same as text) are done first, before those
# rules can: the text goes, and each ASCII-digit byte after the offset becomes 3x, one per pass of the :a loop. No digit
# of the IMSI is left wherever a row break splits it, and every byte keeps its place.
# Keys first: the rows under a label that names a key or a SIM answer (the IKE keys, CK/IK, RES, RAND, AUTN, MAC) become
# <secret>, whatever they hold. The label line itself is printed as it is (n), and the loop goes on to the next label.
# (A 3.0.0-14-debug report showed them: the rules below only hide digits.)
# The IMEI, which iked sends in a DEVICE_IDENTITY notify for networks marked "imei" in data/epdg-networks (type 41101 =
# a0 8d, then the data 00 09 01 and the 15 digits as 8 BCD bytes; 00 09 02 and the IMEISV's 16 on "imeisv" networks):
# in a dump row whose text is gone, what follows a0 8d, or 00 09 01/02 at the start of a value's first row, becomes
# <device id> (anywhere in a row it also hid a gateway's
# own notify once). In any other dump row, two neighbouring bytes of the phone's own IMEI (read from
# deviceproperties, BCD built here) become xx xx, and so does a byte next to one already masked, until nothing changes.
# Both run before the digit and hex rules can change those bytes. VOLTE_DEVICE_PROPERTIES replaces the PPS path (tests).
scrub() {
    imei_sed=:v
    imei_prev=
    for imei_byte in $(sed -n -r 's/^IMEI::([0-9]{15})$/\1/p' \
        "${VOLTE_DEVICE_PROPERTIES:-/pps/services/private/deviceproperties}" 2>/dev/null |
        sed -r 's/([0-9])([0-9])/\2\1 /g; s/([0-9])$/f\1/'); do
        [ -z "$imei_prev" ] || imei_sed="$imei_sed
/\\* [0-9a-fA-F]{4} /s/\\b($imei_prev)( {1,2})($imei_byte|xx)\\b/xx\\2xx/Ig
/\\* [0-9a-fA-F]{4} /s/\\b($imei_prev|xx)( {1,2})($imei_byte)\\b/xx\\2xx/Ig"
        imei_prev=$imei_byte
    done
    [ -z "$imei_prev" ] || imei_sed="$imei_sed
tv"
    key_sed=':top
        /\* (dh_secret|skeyseed|sk_[a-z]|(init|resp)_sk_[a-z]|ik|ck|key|Shared Secret|prf[0-9]|auth_data|res|rand|autn|mac)=/{
        :k
        n
        /\* [0-9a-fA-F]{4} /{
        s/(\* [0-9a-fA-F]{4}) .*/\1 <secret>/
        bk
        }
        btop
        }'
    # Never seen on a phone's sed: if it refuses this block, the report keeps its other rules.
    echo x | sed -r -e "$key_sed" > /dev/null 2>&1 || key_sed=:nokeys
    sed -r \
        -e "$key_sed" \
        -e 's/(\* [0-9a-fA-F]{4}( [0-9a-fA-F]{2}){1,8}( ?( [0-9a-fA-F]{2}){1,8})?) .*/\1/' \
        -e 's/(\* [0-9a-fA-F]{4}(  ?[0-9a-fA-F]{2})*  ?a0  ?8d) .*/\1 <device id>/I' \
        -e 's/(\* 0000  ?00  ?09  ?0[12]) .*/\1 <device id>/' \
        -e "$imei_sed" \
        -e :a -e 's/(\* [0-9a-fA-F]{4}(  ?[0-9a-fA-Fx]{2})*  ?3)[0-9]\b/\1x/' -e ta \
        -e '/(Authorization|WWW-Authenticate)[ ]*:[ ]*Digest /I!s/(Authorization|WWW-Authenticate|Proxy-Authenticate|Authentication-Info)[ ]*:.*/\1: <hidden>/Ig' \
        -e '/(Authorization|WWW-Authenticate)[ ]*:/I!s/\b(nonce|cnonce|response|opaque|auts)[ ]*=[ ]*("[^"]*"|[^ ,;]*)/\1=<hidden>/Ig' \
        -e 's/\b(response|cnonce)="([0-9a-f]{8})([0-9a-f]{8})([0-9a-f]{8})([0-9a-f]{8})"/\1="\2-\3-\4-\5"/Ig' \
        -e 's/\b(rand|autn|ck|ik|res|kc)[ ]*=[ ]*("[^"]*"|[^ ,;]*)/\1=<hidden>/Ig' \
        -e 's/\b(username|password|passwd|pwd|secret|token|localid|localpsk|gwpsk)"?[ ]*[=: ][ ]*("[^"]*"|[^ ,;]*)/\1=<hidden>/Ig' \
        -e 's/\b(imsi|imei|imeisv|meid|iccid|msisdn|impi|impu|mdn)\b"?[ ]*[=:[][ ]*"?[^ ,;"<>]+/\1=<hidden>/Ig' \
        -e 's/\b(utran-cell-id-3gpp|i-wlan-node-id|lte_cell_id|cell_?id|cell_identity|lac|tac)"?[ ]*[=:][ ]*"?[0-9a-fx]+/\1=<hidden>/Ig' \
        -e 's/(tacLac|cellId)[ ]+[0-9]+/\1 <hidden>/g' \
        -e 's/(call to ).*( changes state)/\1<hidden>\2/g' \
        -e 's/(RP-[A-Z]+|[RT]X Text)[ ]*[:=].*/\1: <hidden>/g' \
        -e 's/((MT msg data|SMSC)\[[^]]+\][ ]*=).*/\1 <hidden>/g' \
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
        -e 's/\b3[0-9]([ :]?3[0-9]){5,}\b/<digits>/g' \
        -e 's/\b[0-9A-Fa-f]{2}([ :][0-9A-Fa-f]{2}){15,}\b/<hex>/g' \
        -e 's/\b[0-9A-Fa-f]{16,}\b/<hex>/g' \
        -e 's/[0-9]{8}-[0-9]{6}-[0-9]{1,2}/<num>/g' \
        -e 's/\+?[0-9]{9,}/<num>/g' \
        -e 's/\+[0-9]{6,}/<num>/g'
}

# Sockets on SIP ports only (ims_rrm's 500xx sec-agree ports, 5060-5069, the P-CSCF's 9900/9950): which one still holds a
# port ims_rrm cannot bind ("Bind failed ... :50003"). Other ports stay out: they are other apps' connections. BB10's
# netstat has no -p and cuts long IPv6 addresses; the port stays visible.
sip_sockets() {
    echo "--- sip sockets $(date)"
    netstat -an 2>&1 | grep -E '\.(500[0-9][0-9]|506[0-9]|99[05]0) '
}

# Wi-Fi calling: interfaces, routes and IPsec state as they are now. The SA dump loses its key lines. Of the VPN status
# only the P-CSCF list the ePDG gave is kept.
net_state() {
    {
        echo "--- ifconfig"
        ifconfig -a
        echo "--- IPv4 routes"
        netstat -rn -f inet
        echo "--- IPv6 routes"
        netstat -rn -f inet6
        echo "--- P-CSCF from the ePDG"
        sed -n 's/.*"pcscf":\(\[[^]]*\]\).*/\1/p' /pps/services/vpn/status
        echo "--- IPsec policies"
        setkey -DP
        echo "--- IPsec SAs (keys removed)"
        setkey -D | sed -r '/^[[:space:]]*[AE]:/d; /^[[:space:]]*([0-9a-f]{8} ?)+[[:space:]]*$/d'
    } 2>&1
}

# $1: the reason. Saves what is about to be lost (slog first) in a root-only raw file and returns; the packet capture
# and the scrubbing run on in the background, which then removes the raw file. One left by a reboot goes here.
snapshot() {
    umask 077
    stamp=$(date +%Y%m%d-%H%M%S)
    raw=/var/tmp/.volte-snap-$$
    mkdir -p "$SNAPS" || exit 1
    for left in /var/tmp/.volte-snap-*.pid; do
        [ -f "$left" ] && ! kill -0 "$(cat "$left")" 2>/dev/null && rm -f "${left%.pid}".*
    done
    slog2info -b "$SLOG_BUFFERS" > "$raw.slog" 2>&1
    {
        echo "=== $1 $(date)"
        sip_sockets
        echo "--- P-CSCF routes ims_rrm asked for"
        grep '^add host' /var/tmp/bb10-volte/ims-start.log
        net_state
        echo "--- counters before"
        netstat -s
    } > "$raw.state" 2>&1
    (
        pids=
        for ifc in $(ifconfig -l); do
            case $ifc in
            ipsec*) tcpdump -n -q -l -s 96 -c 200 -i "$ifc" > "$raw.dump-$ifc" 2>&1 & pids="$pids $!" ;;
            esac
        done
        if [ -n "$pids" ]; then
            sleep 10
            kill $pids 2>/dev/null
            sleep 1
        fi
        {
            cat "$raw.state"
            for dump in "$raw".dump-*; do
                [ -f "$dump" ] && echo "--- 10 s on ${dump##*.dump-}" && cat "$dump"
            done
            echo "--- counters after"
            netstat -s
            echo "--- slog"
            cat "$raw.slog"
        } 2>&1 | scrub > "$SNAPS/.snap-$stamp-$1"
        rm -f "$raw".*
        mv "$SNAPS/.snap-$stamp-$1" "$SNAPS/snap-$stamp-$1.txt"
        n=0
        ls -r "$SNAPS" | while read -r old; do
            n=$((n + 1))
            [ "$n" -gt "$SNAPS_KEPT" ] && rm -f "$SNAPS/$old"
        done
    ) < /dev/null > /dev/null 2>&1 &
    echo $! > "$raw.pid"
}

if [ "$1" = snap ]; then
    snapshot "$2"
    exit 0
fi

OUT=${1:-/accounts/1000/shared/documents/volte-debug}
mkdir -p "$OUT" || { echo "Cannot create $OUT"; exit 1; }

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

# The LTE feature bits given to the modem (data/default-fgi-<id>).
save /pps/services/carrier_config/radio_common/cellular_protocol_configuration pps-radio-common.txt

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

sip_sockets | scrub > "$OUT/sockets.txt"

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
    # Only the -debug package has it: the LTE bearer messages of the calls.
    capture=$addon/data/modem-capture.sh
    [ -f "$capture" ] && cat "$capture" | sh -s report "$daemon" 2>&1 | scrub > "$OUT/modem.txt"
    # Also -debug only: the IKE packets on Wi-Fi since the last report or boot, the cleartext ones in hex
    # (tools/ike_capture.py decodes them). It ends and restarts only its own tcpdump, before the 20 s capture below.
    capture=$addon/data/ike-capture.sh
    [ -f "$capture" ] && cat "$capture" | sh -s report "$addon/data" 2>&1 | scrub > "$OUT/ike.txt"
    [ -f "$capture" ] && cat "$capture" | sh -s esp-report 2>&1 | scrub > "$OUT/esp.txt"
    # Every profile the daemon may edit (the ePDG block goes into hand-written ones too) and the ePDG gateways from DNS.
    for xml in "$addon"/data/carrier-*-volte.xml "$addon"/data/epdg-gw-*; do
        [ -f "$xml" ] && save "$xml" "${xml##*/}"
    done
else
    echo "ims_manager not found: it is not running, or this was not run as root." > "$OUT/addon.txt"
fi

net_state | scrub > "$OUT/network.txt"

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

slog2info -b "$SLOG_BUFFERS" 2>&1 |
    scrub > "$OUT/slog2info.txt"

# Already scrubbed. The daemon log names each one (SNAPSHOT: <reason>).
for snap in "$SNAPS"/snap-*.txt; do
    [ -f "$snap" ] && cp "$snap" "$OUT/"
done

# Files are owned by root; this lets the normal user read and delete them.
chmod -R g+rwX "$OUT"

echo "Done. Personal data is filtered out, but the filter can miss things:"
echo "skim the files before sharing them."
