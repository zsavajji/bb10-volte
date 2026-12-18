#!/bin/sh
# Feeds invented personal data through scrub() from volte-debug.sh and checks that the
# secrets are gone and the debugging content is not. No phone needed.
#   sh tests/test_scrub.sh
# scrub() needs GNU sed, as on the phone (\b, the I flag): macOS sed cannot run it.

SCRIPT=$(dirname "$0")/../volte-debug.sh
FAILS=0

# The real function, never a copy.
fn=$(sed -n '/^scrub() {$/,/^}$/p' "$SCRIPT")
case $fn in
'scrub() {'*'
}') eval "$fn" ;;
*) echo "FAIL cannot find scrub() { ... } in $SCRIPT"; exit 1 ;;
esac

if sed --version 2>/dev/null | grep -q GNU; then
    :
elif command -v gsed >/dev/null; then
    sed() { gsed "$@"; }
else
    echo "SKIPPED: scrub test needs GNU sed (brew install gnu-sed)"
    exit 0
fi

R=$(mktemp -d)
IN=$R/in
OUT=$R/out

# All values are invented. Each "#" line names the scrub() expression the lines below exercise.
grep -v '^#' > "$IN" <<'EOF'
# (Authorization|WWW-Authenticate): Digest keeps the challenge and the answer, not the user name or the keys
Authorization: Digest username="fakeuser01@ims.mnc001.mcc222.3gppnetwork.org", realm="ims.mnc001.mcc222.3gppnetwork.org", nonce="KEPTnonceZZ01+/w==", uri="sip:ims.mnc001.mcc222.3gppnetwork.org", response="0123456789abcdef0123456789012345", algorithm=AKAv1-MD5, cnonce="fedcba9876543210fedcba9876543210", qop=auth, nc=00000002, auts="KEPTautsZZ02=="
WWW-Authenticate: Digest realm="ims.mnc001.mcc222.3gppnetwork.org",nonce="KEPTnonceZZ03==",algorithm=AKAv1-MD5,qop="auth",ik="FAKEikZZ41",ck="FAKEckZZ42"
Authorization: Digest username="222010000000043
# Any other login header: the whole value
Authorization: Basic FAKEbasicZZ44
Proxy-Authenticate: Digest realm="fake", nonce="FAKEnonceZZ45"
Authentication-Info: qop=auth, rspauth="FAKErspauthZZ04", nextnonce="FAKEnextnonceZZ05"
# The same fields outside those headers, and the keys anywhere
ims_rrm: AKA challenge rand=FAKErandZZ06 autn=FAKEautnZZ07 nonce = "FAKEnonceZZ08=="
ims_rrm: AKA result res=FAKEresZZ09 ck=FAKEckZZ10 ik=FAKEikZZ11
# (username|password|...|localid|localpsk|gwpsk)[=: ]
ims_rrm: {"username":"fakeuser12", "password":"fake pass 13"}
iked: profile ims localid: 0222010000000014@nai.epc.mnc001.mcc222.3gppnetwork.org localpsk: FAKEpskZZ15 gwpsk=FAKEgwpskZZ16
# (imsi|imei|imeisv|meid|iccid|msisdn|impi|impu|mdn)[=:[]
imsi::222010000000017
[n]iccid::89390100000000000018
msisdn::+390000000019
radio_device_info:json:{"imei":"350000000000020","imeisv":"3500000000002101","meid":"A1B2C3D4E5F6A7"}
cellular_control: IMSI[222010000000022] loaded
# (utran-cell-id-3gpp|lte_cell_id|cell_?id|cell_identity|lac|tac)[=:]
P-Access-Network-Info: 3GPP-E-UTRAN-FDD;utran-cell-id-3gpp=222010a1b2c3d4e5
cell_info:json:{"cell_id":"0x2c3d4e6","lac":"0x0a1c","tac":"0x0a1d","mcc":"222","mnc":"01"}
qct_rrm: serving cell_id=1234561 lac: 41901 tac=41902 mcc=222 mnc=01
P-Access-Network-Info: IEEE-802.11n;i-wlan-node-id=deadbeef0036
# (tacLac|cellId) <digits>
ims_rrm: plmn 22201 tacLac 41903 cellId 1234562
# (call to ).*( changes state)
bb10_volte: call to +390000000023 changes state 3
bb10_volte: call to 8800991 changes state 6
# (RP-[A-Z]+|[RT]X Text):
ims_rrm: RP-DATA: RP-OA +390000000024 fake sms body text
ims_rrm: TX Text: hello fake outgoing body
ims_rrm: RX Text: fake incoming body reply
# (Addr\[..\]=|asciiToDtmf: \[..\]:)
ims_rrm: Addr[0]=8800992 type 129
bb10_volte: asciiToDtmf: [x]: 8800993
# (urn:gsma:imei:|urn:uuid:); the imei one is caught first by the imsi|imei|... expression
Contact: <sip:+390000000025@[2001:db8::5]:5060>;+sip.instance="<urn:gsma:imei:35000000-000026-0>";expires=600
Contact: <sip:fakeuser27@[2001:db8::5]:5060>;+sip.instance="<urn:uuid:0badf00d-0000-4000-8000-00000000c0de>"
# "display name" <sip: / <tel:
From: "Fake Display Name" <sip:+390000000028@ims.mnc001.mcc222.3gppnetwork.org>;tag=fake01
P-Asserted-Identity: "Fake Caller" <tel:+390000000029>
# Display name without quotes; a header with no name stays as it is
From: Fake Unquoted <sip:+390000000040@ims.mnc001.mcc222.3gppnetwork.org>;tag=fake02
# tel:
P-Associated-URI: <sip:+390000000030@ims.mnc001.mcc222.3gppnetwork.org>, <tel:8800994;phone-context=ims.mnc001.mcc222.3gppnetwork.org>
INVITE tel:+390000000031 SIP/2.0
# masked number: [+0-9]*\*{3,}[0-9]*
bb10_volte: dialling +39***123 over IMS
# user part before @
REGISTER sip:ims.mnc001.mcc222.3gppnetwork.org SIP/2.0
To: <sip:0222010000000032@ims.mnc001.mcc222.3gppnetwork.org>
iked: EAP identity fake_user.01@example.invalid
To: <sip:8800937;phone-context=ims.mnc001.mcc222.3gppnetwork.org@ims.mnc001.mcc222.3gppnetwork.org;user=phone>
# UUID
vpn_pps: profile deadbeef-dead-4bee-8eef-deadbeefcafe connected
# MAC
	address: de:ad:be:ef:00:01
	ether de:ad:be:ef:00:38 de:ad:be:ef:00:39
# EUI-64 interface id: ..ff:fe..
	inet6 fe80::211:22ff:fe33:4455%bcm0 prefixlen 64 scopeid 0x2
# 16+ hex digits
iked: SK_ei deadbeefcafebabefeedface00c0ffee
# IMEI as 8-6-1 digits
ims_rrm: device id 35000000-000033-1
# 9+ digits
bb10_volte: subscriber 3330000034 registered
# + and 6+ digits
bb10_volte: forwarding to +3900035
# iked -v5 packet dumps: ASCII digits as hex bytes (the IMSI in IDi), and 16+ spaced bytes (keys, RAND, RES)
iked: IDi 30 32 32 32 30 31 30 30 30 30 30 30 30 30 34 37 40
iked: SK_d dd:ad:be:ef:ca:fe:ba:be:fe:ed:fa:ce:00:c0:ff:48
iked: EAP de ad be ef ca fe ba be fe ed fa ce 00 c0 ff 49 aa
# Must survive
[BBE] IMS_ROUTE: 10.0.0.1 via 10.0.0.2
[BBE] IMS_ROUTE6: 2001:db8:10::1 via fe80::1 dev ipsec0
Dec 11 20:48:01.123  ims_rrm.258105  main  0  SIP/2.0 503 Service Unavailable
2026-12-11 20:48:01 [BBE] REGISTER failed, code 503
Via: SIP/2.0/UDP 10.20.30.40:5060;branch=z9hG4bKfake01
network_service:n:2098186
gid1::4b4f
[BBE] carrier 182: loaded carrier-182-volte.xml
[BBE] ePDG reached on port 4500
Package-Version: 2.51-74
[BBE] ims_rrm patched at 0x1fc032, status 0x60021
iked: EAP Failure 04 07 00 04
iked: AKA Notification 01 07 00 0c 17 0c 00 00 0c 01 40 00
EOF

scrub < "$IN" > "$OUT"

# Lines in file $2 holding $1, with what scrub made of them (scrub keeps line numbers).
show() {
    grep -nF -- "$1" "$2" | while IFS=: read -r n _; do
        echo "     in:  $(sed -n "${n}p" "$IN")"
        echo "     out: $(sed -n "${n}p" "$OUT")"
    done
}

gone() {
    if grep -qF -- "$1" "$OUT"; then
        echo "FAIL leaked: $1"
        show "$1" "$OUT"
        FAILS=$((FAILS + 1))
    else
        echo "ok   gone: $1"
    fi
}

kept() {
    if grep -qF -- "$1" "$OUT"; then
        echo "ok   kept: $1"
    else
        echo "FAIL scrubbed away: $1"
        show "$1" "$IN"
        FAILS=$((FAILS + 1))
    fi
}

echo "--- personal data is gone"
gone fakeuser01
gone FAKEikZZ41
gone FAKEckZZ42
gone 222010000000043
gone FAKEbasicZZ44
gone FAKEnonceZZ45
gone FAKErspauthZZ04
gone FAKEnextnonceZZ05
gone FAKErandZZ06
gone FAKEautnZZ07
gone FAKEnonceZZ08
gone FAKEresZZ09
gone FAKEckZZ10
gone FAKEikZZ11
gone fakeuser12
gone 'fake pass 13'
gone 0222010000000014
gone FAKEpskZZ15
gone FAKEgwpskZZ16
gone 222010000000017
gone 89390100000000000018
gone 390000000019
gone 350000000000020
gone 3500000000002101
gone A1B2C3D4E5F6A7
gone 222010000000022
gone 0a1b2c3d4e5
gone 2c3d4e6
gone 0a1c
gone 0a1d
gone deadbeef0036
gone 1234561
gone 41901
gone 41902
gone 41903
gone 1234562
gone 390000000023
gone 8800991
gone 390000000024
gone 'fake sms body text'
gone 'hello fake outgoing body'
gone 'fake incoming body reply'
gone 8800992
gone 8800993
gone 390000000025
gone 35000000-000026
gone fakeuser27
gone 0badf00d-0000-4000-8000-00000000c0de
gone 'Fake Display Name'
gone 390000000028
gone 'Fake Caller'
gone 390000000029
gone 'Fake Unquoted'
gone 390000000040
gone 390000000030
gone 8800994
gone 390000000031
gone '***123'
gone 0222010000000032
gone fake_user.01
gone 8800937
gone deadbeef-dead-4bee-8eef-deadbeefcafe
gone de:ad:be:ef:00:01
gone de:ad:be:ef:00:38
gone de:ad:be:ef:00:39
gone 22ff:fe33:4455
gone deadbeefcafebabefeedface00c0ffee
gone 35000000-000033
gone 3330000034
gone +3900035
gone '30 32 32 32 30 31'
gone 'fa:ce:00:c0:ff:48'
gone 'fa ce 00 c0 ff 49'

echo "--- debugging content is kept"
kept 'nonce="KEPTnonceZZ01+/w=="'
kept 'response="01234567-89abcdef-01234567-89012345"'
kept 'cnonce="fedcba98-76543210-fedcba98-76543210"'
kept 'nc=00000002, auts="KEPTautsZZ02=="'
kept 'nonce="KEPTnonceZZ03=="'
kept '[BBE] IMS_ROUTE: 10.0.0.1 via 10.0.0.2'
kept '2001:db8:10::1 via fe80::1 dev ipsec0'
kept '@[2001:db8::5]:5060>'
kept 'inet6 fe80::'
kept 'IEEE-802.11n'
kept 'To: <sip:<hidden>@ims.mnc001.mcc222.3gppnetwork.org>'
kept 'SIP/2.0 503 Service Unavailable'
kept 'code 503'
kept 'REGISTER sip:ims.mnc001.mcc222.3gppnetwork.org SIP/2.0'
kept '@ims.mnc001.mcc222.3gppnetwork.org>;tag=fake01'
kept 'mcc=222 mnc=01'
kept '"mcc":"222","mnc":"01"'
kept 'network_service:n:2098186'
kept '2026-12-11 20:48:01'
kept 'Dec 11 20:48:01.123  ims_rrm.258105'
kept 'gid1::4b4f'
kept 'carrier 182: loaded carrier-182-volte.xml'
kept '10.20.30.40:5060'
kept 'port 4500'
kept 'Package-Version: 2.51-74'
kept '0x1fc032'
kept '0x60021'
kept '04 07 00 04'
kept '01 07 00 0c 17 0c 00 00 0c 01 40 00'

rm -rf "$R"
[ "$FAILS" = 0 ] && echo "All passed." || { echo "$FAILS failed."; exit 1; }
