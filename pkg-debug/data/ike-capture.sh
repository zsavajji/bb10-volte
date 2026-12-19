# Only in the -debug package. Records the IKE packets of the Wi-Fi calling logins on the Wi-Fi interface, across logins,
# to see whether the phone's IKE_SA_INIT leaves and whether anything comes back: the report's own 20 s capture misses a
# login that ended before it. Run as "cat this | sh -s <command>".
#   start <data folder>      from start.sh, after the daemon
#   report <data folder>     prints the cleartext packets in hex and one line for each other packet, from volte-debug.sh
#                            (tools/ike_capture.py decodes them, as this tcpdump cannot decode IKEv2); recording goes on
#                            afterwards
#   esp-report               prints the headers recorded on the tunnel (below), from volte-debug.sh; recording goes on
#   stop
# A second recording, since 3.0.0-17: the headers of ESP packets on the tunnel's own interface (ipsecN), i.e. the
# protected SIP between the phone and the P-CSCF as it enters and leaves the tunnel (incoming ones still carry the
# tunnel's outer IP header, hence the filter's ip[29] and ip[26]: the inner packet's protocol): addresses, SPI, sequence number
# and size, 64 bytes of each packet and never more. It is there to show which SPI the packets carry that the kernel
# counts as "esp packets with no SA" (Beeline: incoming calls arrive over 2G while the phone is registered over
# Wi-Fi). Voice (RTP) is not ESP and is not recorded. A loop waits for a running ipsecN, records on it until it goes
# away, and starts a new file for the next tunnel; the eight newest files are kept.
# Only packets to or from the carrier's gateways (data/epdg-gw-*) and ICMP errors about packets sent to them are
# recorded: other IKE on this Wi-Fi, such as the user's own VPN, is left alone. The first IKE exchange (IKE_SA_INIT) is
# cleartext and carries no identity; everything after it is encrypted. The capture file never leaves the phone. The
# report prints the cleartext packets without their link-layer header (no MAC address), and of the encrypted ones only
# time, addresses and size: their bytes were never needed, and the debug package's iked log can hold the keys to them.
# No function may be called stop: the phone's shell has an alias of that name.
PATH=/proc/boot:/bin:/usr/bin:/sbin:/usr/sbin:/base/bin:$PATH; export PATH
CAP=/var/tmp/volte-ike.pcap
ERR=/var/tmp/volte-ike.err
PING=/var/tmp/volte-ike.ping
ESP=/var/tmp/volte-esp
ESPRUN=/var/tmp/volte-esp.run

# Ours only, by its output file: the debug report runs its own tcpdump on the same interface.
pids() { pidin arg | grep -e "[-]w $CAP" | while read -r pid rest; do echo "$pid"; done; }

# tcpdump writes out what it captured only when it is stopped.
end_capture() {
    p=$(pids)
    [ -n "$p" ] && kill $p && sleep 1
}

# The gateway addresses, IPv4 only (the daemon resolves nothing else).
gateways() {
    for a in $(cat "$1"/epdg-gw-* 2>/dev/null); do
        case $a in *[!0-9.]*) ;; *) echo "$a" ;; esac
    done
}

# IKE on 500; IKE on 4500, which has four zero bytes before the IKE header, unlike ESP and the one-byte NAT keepalive;
# ICMP unreachable errors that quote a packet sent to a gateway (the quoted IP header starts at icmp[8], its
# destination at icmp[24]).
capture_filter() {
    hosts=
    quoted=
    for a in $(gateways "$1"); do
        hosts="$hosts${hosts:+ or }host $a"
        q=$(echo "$a" | sed -r 's/^([0-9]+)\.([0-9]+)\.([0-9]+)\.([0-9]+)$/(icmp[24] = \1 and icmp[25] = \2 and icmp[26] = \3 and icmp[27] = \4)/')
        quoted="$quoted${quoted:+ or }$q"
    done
    [ -n "$hosts" ] || return 1
    echo "((udp port 500 or (udp port 4500 and udp[8:4] = 0)) and ($hosts)) or (icmp[0] = 3 and ($quoted))"
}

# "on" may not search PATH.
tcpdump_path() {
    for d in /usr/sbin /usr/bin /sbin /bin /base/usr/sbin /base/sbin /base/bin; do
        [ -x "$d/tcpdump" ] && echo "$d/tcpdump" && return
    done
    echo tcpdump
}

# -C 1 -W 2: tcpdump's own ring, two files of about 1 MB.
begin_capture() {
    end_capture
    filter=$(capture_filter "$1") || {
        echo "not recording: no gateway address yet (starts with the next report or boot)"
        return
    }
    umask 077
    on -d "$(tcpdump_path)" -n -p -U -s 0 -i bcm0 -C 1 -W 2 -w "$CAP" "$filter" < /dev/null > "$ERR" 2>&1
    sleep 2
    [ -n "$(pids)" ] && echo "recording" || echo "not recording:" $(cat "$ERR" 2>&1)
}

print_report() {
    echo "report $(date)"
    [ -n "$(pids)" ] && echo "capture running" || echo "capture NOT running"
    echo "tcpdump said:" $(cat "$ERR" 2>&1)
    end_capture
    ls -l "$CAP"* 2>&1
    # Whether the gateways answer at all. ping runs in the background and is stopped after 5 s: its options are unknown
    # here. On SIGINT it prints its counts; its output is buffered, so a plain kill would lose it.
    n=0
    for a in $(gateways "$1"); do
        [ "$n" -lt 2 ] || break
        n=$((n + 1))
        echo "--- ping $a"
        ping -c 3 "$a" < /dev/null > "$PING" 2>&1 &
        sleep 5
        kill -INT $! 2>/dev/null && sleep 1 && kill $! 2>/dev/null
        [ -s "$PING" ] && cat "$PING" || echo "ping printed nothing: no reply within 5 s"
    done
    rm -f "$PING"
    files=$(ls -tr "$CAP"* 2>/dev/null)
    [ -n "$files" ] || echo "-- no IKE capture file"
    # Cleartext: IKE_SA_INIT (exchange type 34, 18 bytes into the IKE header, which starts at udp[8] on 500 and at udp[12]
    # on 4500, after the four zero bytes) and ICMP.
    clear="(udp port 500 and udp[26] = 34) or (udp port 4500 and udp[8:4] = 0 and udp[30] = 34) or icmp"
    for f in $files; do
        echo "--- $f"
        echo "-- cleartext packets (IKE_SA_INIT, ICMP), in hex"
        tcpdump -n -tttt -x -s 0 -r "$f" "$clear" 2>&1
        echo "-- the other packets, without their bytes"
        tcpdump -n -tttt -s 0 -r "$f" "not ($clear)" 2>&1
    done
    begin_capture "$1"
}

# Ours only, by the output file's prefix.
esp_pids() { pidin arg | grep -e "[-]w $ESP-" | while read -r pid rest; do echo "$pid"; done; }

esp_end() {
    rm -f "$ESPRUN"
    p=$(esp_pids)
    [ -n "$p" ] && kill $p && sleep 1
}

# The first running ipsecN, if any. Kept as text for the loop below, which is a shell of its own.
TUNNEL_IF='tunnel_if() {
    ifconfig -a 2>/dev/null | sed -n "s/^\(ipsec[0-9][0-9]*\): flags=[0-9a-f]*<[^>]*RUNNING.*/\1/p" | sed -n 1p
}'
eval "$TUNNEL_IF"

# The loop ends when the run file no longer holds its token: esp_end removes it and stops the tcpdump it waits on.
# $1 token, $2 run file, $3 tcpdump, $4 output prefix
ESP_LOOP='while [ "$(cat "$2" 2>/dev/null)" = "$1" ]; do
    i=$(tunnel_if)
    if [ -n "$i" ]; then
        ls -t "$4"-* 2>/dev/null | sed 1,7d | while read -r old; do rm -f "$old"; done
        "$3" -n -p -U -s 64 -i "$i" -w "$4-$(date +%m%d-%H%M%S)" "ip proto 50 or ip6 proto 50 or (ip proto 4 and ip[29] = 50) or (ip proto 41 and ip[26] = 50)" > "$4.err" 2>&1
    fi
    sleep 5
done'

# The loop must be a new shell (sh -c), not a ( ... ) & of this one: the phone's ksh keeps the caller's pipe open in
# such a subshell whatever its output is sent to, so "$(... | sh -s start)" in start.sh never returned and the daemon
# was never started (3.0.0-17-debug to -20-debug; the debug report hung on it too).
esp_begin() {
    esp_end
    umask 077
    tok="$(date +%m%d%H%M%S)-$$" # the phone's date has no %s
    echo "$tok" > "$ESPRUN"
    sh -c "$TUNNEL_IF
$ESP_LOOP" esp-loop "$tok" "$ESPRUN" "$(tcpdump_path)" "$ESP" < /dev/null > /dev/null 2>&1 &
    echo "tunnel ESP recording: waiting for a tunnel"
}

esp_report() {
    echo "esp report $(date)"
    [ -n "$(esp_pids)" ] && echo "recording on a tunnel now" || echo "not recording now (no tunnel, or tcpdump failed)"
    echo "tcpdump said:" $(cat "$ESP.err" 2>&1)
    echo "tunnel interface now: $(tunnel_if)"
    esp_end
    ls -l "$ESP"-* 2>&1
    for f in $(ls -tr "$ESP"-* 2>/dev/null); do
        echo "--- $f"
        tcpdump -n -tttt -r "$f" 2>&1
    done
    echo "--- esp counters"
    netstat -s 2>/dev/null | grep -E 'esp packets|no SA'
    esp_begin
}

case $1 in
start) begin_capture "$2"; esp_begin ;;
report) print_report "$2" ;;
esp-report) esp_report ;;
stop) end_capture; rm -f "$CAP"* "$ERR"; esp_end; rm -f "$ESP"-* "$ESP.err" ;;
esac
