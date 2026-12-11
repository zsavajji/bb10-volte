# Wi-Fi calling IPsec capture. Run as root on the phone, with Wi-Fi calling ON:
#   sh -s [seconds] < /var/tmp/volte-pfkey.sh      (default 120; files in /var/tmp cannot be run by path)
# Writes /var/tmp/volte-pfkey-<time>.txt. Key material and IMSIs are removed before anything is written.
SECS=${1:-120}
OUT=/var/tmp/volte-pfkey-$(date +%Y%m%d-%H%M%S).txt
RAW=/var/tmp/volte-pfkey.raw
MOD=/var/addons/volte/init/devnp-volte-swcrypto.so

# Keys (setkey -x "key=", setkey -D key hex), 14-15 digit IMSIs, and the NAI user part.
scrub() {
    sed -e 's/key=.*/key= <removed>/' \
        -e 's/^\([[:space:]]*[AE]: [^ ]*\).*/\1 <removed>/' \
        -e 's/[0-9]\{14,15\}/<imsi>/g' \
        -e 's/[^ ":=]*@nai\./<nai>@nai./g'
}

state() {
    echo "== $1 $(date)"
    grep Package-Version /var/addons/volte/MANIFEST
    pidin -p io-pkt-v6-hc mem | grep -i -e volte -e sbgse
    mount -T io-pkt -o status $MOD 2>/dev/null; echo "swcr registered: rc=$? (0 = yes)"
    K32=0x000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f
    K16=0x000102030405060708090a0b0c0d0e0f
    K20=0x000102030405060708090a0b0c0d0e0f10111213
    n=0
    # Throwaway SAs on documentation addresses, deleted right away: $1 = "src dst proto", $2 = the rest.
    t() {
        n=$((n + 1)); spi=$((0x7ef00 + n))
        r=$(echo "add $1 $spi $2;" | setkey -c 2>&1)
        echo "delete $(echo "$1" | sed 's/\[4500\]//g') $spi;" | setkey -c >/dev/null 2>&1
        echo "SA test $n [$1 $2]: ${r:-OK}" | sed 's/0x[0-9a-f]\{16,\}/K/g'
    }
    t "192.0.2.1 192.0.2.2 esp" "-m transport -E rijndael-cbc $K32 -A hmac-sha256 $K32"
    t "192.0.2.1 192.0.2.2 esp" "-m transport -E rijndael-cbc $K16 -A hmac-sha1 $K20"
    t "192.0.2.1 192.0.2.2 esp" "-m transport -E null -A hmac-sha1 $K20"
    t "192.0.2.1[4500] 192.0.2.2[4500] esp-udp" "-m tunnel -E rijndael-cbc $K32 -A hmac-sha256 $K32"
    t "192.0.2.1[4500] 192.0.2.2[4500] esp-udp" "-m tunnel -E rijndael-cbc $K16 -A hmac-sha256 $K32"
}

{
    state before
    echo "== capture ${SECS}s"
} > $OUT 2>&1

setkey -x > $RAW 2>&1 &
P=$!
sleep $SECS
kill $P 2>/dev/null

{
    echo "== PF_KEY traffic (setkey -x)"
    scrub < $RAW
    echo "== iked / vpn_pps / rovemgr log"
    slog2info 2>/dev/null | grep -e 'iked\.' -e 'vpn_pps\.' -e 'rovemgr\.' | tail -n 600 | scrub
    echo "== SAs (setkey -D)"
    setkey -D 2>&1 | scrub
    echo "== SPs (setkey -DP)"
    setkey -DP 2>&1
    state after
} >> $OUT 2>&1
rm -f $RAW
echo "Done: $OUT"
