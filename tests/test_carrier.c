/* Run with `make test`. Needs only libxml2 and libcurl on the build host. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

void log_msg(const char *fmt, ...) { (void)fmt; }

#include "carrier_lookup.h"
#include "carrier_profile.h"
#include "carrier_list.h"
#include "carrier_list_rows.h"

#define VOD_ID 284
#define BT_ID 27
#define COOP_ID (AOSP_ID_BASE + 2452)
#define AMP_ID (AOSP_ID_BASE + 3000)
#define BAD_APN_ID (AOSP_ID_BASE + 3001)

static const char k_stock[] =
    "<?xml version=\"1.0\"?>\n<rows>\n"
    "  <row><carrier_id>27</carrier_id><carrier_name>BT Italy</carrier_name><vendor_id>1</vendor_id>"
    "<vendor_id>2</vendor_id><mcc>222</mcc><mnc>010</mnc><efgid>04</efgid></row>\n"
    "  <row><carrier_id>284</carrier_id><carrier_name>Vodafone Italy</carrier_name><vendor_id>3</vendor_id>"
    "<mcc>222</mcc><mnc>010</mnc><efgid></efgid></row>\n"
    "  <row><carrier_id>50</carrier_id><carrier_name>Limited</carrier_name><mcc>208</mcc><mnc>009</mnc><efgid></efgid>"
    "<imsirange><imsimin>1</imsimin><imsimax>2</imsimax></imsirange></row>\n"
    "  <row><carrier_id>60</carrier_id><carrier_name>Login</carrier_name><mcc>222</mcc><mnc>060</mnc><efgid></efgid></row>\n"
    "  <row><carrier_id>61</carrier_id><carrier_name>Two Networks</carrier_name><mcc>222</mcc><mnc>061</mnc><efgid></efgid></row>\n"
    "  <row><carrier_id>61</carrier_id><carrier_name>Two Networks</carrier_name><mcc>222</mcc><mnc>062</mnc><efgid></efgid></row>\n"
    "  <row><carrier_id>62</carrier_id><carrier_name>Unusable</carrier_name><mcc>222</mcc><mnc>063</mnc><efgid></efgid></row>\n"
    "  <row><carrier_id>71</carrier_id><carrier_name>Own APN Unusable</carrier_name><mcc>222</mcc><mnc>071</mnc><efgid></efgid></row>\n"
    "  <row><carrier_id>72</carrier_id><carrier_name>Odd Code</carrier_name><mcc>222</mcc><mnc>072</mnc><efgid></efgid></row>\n"
    "  <row><carrier_id>72</carrier_id><carrier_name>Odd Code</carrier_name><mcc>222</mcc><mnc>073</mnc><efgid></efgid></row>\n"
    "  <row><carrier_id>72</carrier_id><carrier_name>Odd Code</carrier_name><mcc>222</mcc><mnc>074</mnc><efgid></efgid></row>\n"
    "  <row><carrier_id>75</carrier_id><carrier_name>Two Plans</carrier_name><mcc>222</mcc><mnc>075</mnc><efgid></efgid></row>\n"
    "  <row><carrier_id>77</carrier_id><carrier_name>Network and GID</carrier_name><mcc>222</mcc><mnc>077</mnc><efgid></efgid></row>\n"
    "  <row><carrier_id>77</carrier_id><carrier_name>Network and GID</carrier_name><mcc>222</mcc><mnc>077</mnc><efgid>3D</efgid></row>\n"
    "  <row><carrier_id>24</carrier_id><carrier_name>CDMA</carrier_name><mcc>SID</mcc><mnc>5F5</mnc><efgid></efgid></row>\n"
    "</rows>\n";

static const char k_apns[] =
    "<apns version=\"8\">"
    "<apn carrier=\"WEB\" carrier_id=\"2452\" mcc=\"222\" mnc=\"53\" apn=\"internet.coopvoce.it\" type=\"default,ia,supl\"/>"
    "<apn carrier=\"MMS\" carrier_id=\"2452\" mcc=\"222\" mnc=\"53\" apn=\"message.coopvoce.it\" type=\"mms\"/>"
    "<apn carrier=\"Amp\" carrier_id=\"3000\" apn=\"a.net\" type=\"default\" user=\"u&amp;1\" password=\"p&lt;2\"/>"
    "<apn carrier=\"Bad\" carrier_id=\"3001\" apn=\"bad apn&amp;\" type=\"default\"/>"
    "<apn carrier=\"Vod MVNO\" mcc=\"222\" mnc=\"10\" mvno_type=\"gid\" mvno_match_data=\"04\" apn=\"mvno.net\" type=\"default\"/>"
    "<apn carrier=\"Vod\" carrier_id=\"29\" mcc=\"222\" mnc=\"10\" apn=\"vod.android\" type=\"default\"/>"
    "<apn carrier=\"Own\" carrier_id=\"3010\" mcc=\"222\" mnc=\"71\" apn=\"own.v6\" protocol=\"IPV6\" type=\"default\"/>"
    "<apn carrier=\"Placeholder\" mcc=\"222\" mnc=\"63\" apn=\"default\" type=\"default\"/>"
    "<apn carrier=\"Other\" mcc=\"222\" mnc=\"71\" apn=\"borrowed.net\" type=\"default\"/>"
    "<apn carrier=\"Someone\" mcc=\"222\" mnc=\"74\" apn=\"someone.net\" type=\"default\"/>"
    "<apn carrier=\"Login\" mcc=\"222\" mnc=\"60\" apn=\"fresh.net\" type=\"default\"/>"
    "<apn carrier=\"A\" mcc=\"222\" mnc=\"61\" apn=\"first.net\" type=\"default\"/>"
    "<apn carrier=\"B\" mcc=\"222\" mnc=\"62\" apn=\"second.net\" type=\"default\"/>"
    "<apn carrier=\"IPv6\" mcc=\"222\" mnc=\"63\" apn=\"v6.net\" protocol=\"IPV6\" type=\"default\"/>"
    "<apn carrier=\"5G\" mcc=\"222\" mnc=\"63\" apn=\"nr.net\" network_type_bitmask=\"20\" type=\"default\"/>"
    "<apn carrier=\"Virtual\" mcc=\"222\" mnc=\"99\" mvno_type=\"spn\" apn=\"virtual.net\" type=\"default\"/>"
    "<apn carrier=\"Host\" mcc=\"222\" mnc=\"99\" apn=\"host.net\" type=\"default\"/>"
    "<apn carrier=\"Plan 1\" carrier_id=\"3011\" mcc=\"222\" mnc=\"75\" apn=\"web1\" type=\"default,ia,supl\"/>"
    "<apn carrier=\"Plan 2\" carrier_id=\"3011\" mcc=\"222\" mnc=\"75\" apn=\"web2\" type=\"default,ia,supl\"/>"
    "<apn carrier=\"Dual\" carrier_id=\"3020\" mcc=\"222\" mnc=\"76\" apn=\"internet.v6\" protocol=\"IPV4V6\" type=\"default\"/>"
    "<apn carrier=\"GID\" carrier_id=\"3030\" mcc=\"222\" mnc=\"77\" mvno_type=\"gid\" mvno_match_data=\"3D\" apn=\"gid.net\" type=\"default\"/>"
    "<apn carrier=\"Plain\" mcc=\"222\" mnc=\"77\" apn=\"plain.net\" type=\"default\"/>"
    "</apns>";

static const char k_default_config[] =
    "<?xml version=\"1.0\"?>\n"
    "<CarrierConfiguration xmlns=\"http://www.rim.com/CarrierConfig/2012-01\">"
    "<CarrierDataConfiguration><Name>BlackBerry Default</Name><CarrierID>0</CarrierID>"
    "<ServiceConfiguration><Name>internet</Name><RadioAccessTechnology><APN></APN></RadioAccessTechnology></ServiceConfiguration>"
    "<ServiceConfigurationAlias><Name>ims</Name><Reference>internet</Reference></ServiceConfigurationAlias>"
    "<ServiceConfigurationAlias><Name>mms</Name><Reference>internet</Reference></ServiceConfigurationAlias>"
    "<ServiceConfigurationAlias><Name>vvm</Name><Reference>internet</Reference></ServiceConfigurationAlias>"
    "</CarrierDataConfiguration></CarrierConfiguration>\n";

#define CONFIG_HEAD \
    "<?xml version=\"1.0\"?>\n" \
    "<CarrierConfiguration xmlns=\"http://www.rim.com/CarrierConfig/2012-01\"><CarrierDataConfiguration><Name>Stock</Name>"
#define CONFIG_TAIL "</CarrierDataConfiguration></CarrierConfiguration>\n"
#define INTERNET_SERVICE \
    "<ServiceConfiguration><Name>internet</Name><Description>d</Description><AlwaysOn>true</AlwaysOn>" \
    "<RadioAccessTechnology><APN>mobile.vodafone.it</APN></RadioAccessTechnology></ServiceConfiguration>"

/* As Vodafone Italy ships: an attach bearer named ims, with no APN and no IMS settings. */
static const char k_config_attach_bearer[] = CONFIG_HEAD
    "<ServiceConfiguration><Name>ims</Name><LTEAttachService>true</LTEAttachService>"
    "<RadioAccessTechnology><APN></APN></RadioAccessTechnology></ServiceConfiguration>"
    INTERNET_SERVICE CONFIG_TAIL;

/* As the Verizon resellers ship: their own IMS APN, but no IMS settings. */
static const char k_config_own_apn[] = CONFIG_HEAD
    INTERNET_SERVICE
    "<ServiceConfiguration><Name>ims</Name><RadioAccessTechnology><APN>vzwims</APN></RadioAccessTechnology></ServiceConfiguration>"
    CONFIG_TAIL;

/* As AT&T ships: a real IMS service, which must not be touched. */
static const char k_config_real_ims[] = CONFIG_HEAD
    INTERNET_SERVICE
    "<ServiceConfiguration><Name>ims</Name><RadioAccessTechnology><APN>carrier-ims</APN></RadioAccessTechnology>"
    "<IMSConfiguration><RequestPCSCFViaPCO>true</RequestPCSCFViaPCO></IMSConfiguration></ServiceConfiguration>"
    CONFIG_TAIL;

/* As Telekom DE ships: the internet service asks for IPv4 only. */
#define IPV4_INTERNET \
    "<ServiceConfiguration><Name>internet</Name>" \
    "<NetworkInterfaceConfiguration><IPConfiguration><Type>IPv4</Type></IPConfiguration></NetworkInterfaceConfiguration>" \
    "<BearerManagementTimer/><RadioAccessTechnology><APN>stock.net</APN></RadioAccessTechnology></ServiceConfiguration>"

/* Whether this service, not one after it, has this IP type. */
static int service_type_is(const char *xml, const char *name, const char *type)
{
    char tag[64];
    char name_tag[64];
    snprintf(tag, sizeof(tag), "<Type>%s</Type>", type);
    snprintf(name_tag, sizeof(name_tag), "<Name>%s</Name>", name);
    const char *service = strstr(xml, name_tag);
    const char *end = service ? strstr(service, "</ServiceConfiguration>") : NULL;
    const char *found = end ? strstr(service, tag) : NULL;
    return found && found < end;
}

/* How many times tag appears inside the named service. */
static int service_count(const char *xml, const char *name, const char *tag)
{
    char name_tag[64];
    snprintf(name_tag, sizeof(name_tag), "<Name>%s</Name>", name);
    const char *p = strstr(xml, name_tag);
    const char *end = p ? strstr(p, "</ServiceConfiguration>") : NULL;
    int count = 0;
    while (end && (p = strstr(p + 1, tag)) && p < end)
        count++;
    return count;
}

/* Whether a line of text starts with prefix. */
static int count_of(const char *text, const char *needle)
{
    int n = 0;
    for (const char *p = strstr(text, needle); p; p = strstr(p + 1, needle))
        n++;
    return n;
}

static int has_line(const char *text, const char *prefix)
{
    char needle[64];
    snprintf(needle, sizeof(needle), "\n%s", prefix);
    return strncmp(text, prefix, strlen(prefix)) == 0 || strstr(text, needle) != NULL;
}

static void write_text(const char *path, const char *text)
{
    FILE *f = fopen(path, "w");
    assert(f);
    fputs(text, f);
    fclose(f);
}

static char *read_text(const char *path)
{
    static char buf[1024 * 1024];
    FILE *f = fopen(path, "r");
    assert(f);
    size_t len = fread(buf, 1, sizeof(buf) - 1, f);
    fclose(f);
    buf[len] = '\0';
    return buf;
}

/* Enough filler carriers to pass the guard against a truncated download. */
static char *build_textpb(void)
{
    static char buf[64 * 1024];
    size_t n = (size_t)snprintf(buf, sizeof(buf),
        "version: 1\n"
        "carrier_id {\n  canonical_id: 2452\n  carrier_name: \"WEB CoopVoce\"\n"
        "  carrier_attribute {\n    mccmnc_tuple: \"22253\"\n  }\n}\n"
        "carrier_id {\n  canonical_id: 2453\n  carrier_name: \"Vodafone Dup\"\n"
        "  carrier_attribute {\n    mccmnc_tuple: \"22210\"\n  }\n}\n"
        "carrier_id {\n  canonical_id: 3000\n  carrier_name: \"A&B <Mobile>\"\n"
        "  carrier_attribute {\n    mccmnc_tuple: \"22298\"\n    gid1: \"ab\"\n    gid1: \"cd\"\n  }\n}\n"
        "carrier_id {\n  canonical_id: 3001\n  carrier_name: \"Bad APN\"\n"
        "  carrier_attribute {\n    mccmnc_tuple: \"22297\"\n  }\n}\n"
        "carrier_id {\n  canonical_id: 3002\n  carrier_name: \"Host Network\"\n"
        "  carrier_attribute {\n    mccmnc_tuple: \"22299\"\n  }\n}\n"
        "carrier_id {\n  canonical_id: 3003\n  carrier_name: \"SPN MVNO\"\n"
        "  carrier_attribute {\n    mccmnc_tuple: \"22296\"\n    spn: \"mvno\"\n  }\n}\n"
        "carrier_id {\n  canonical_id: 3004\n  carrier_name: \"Plain and Limited\"\n"
        "  carrier_attribute {\n    mccmnc_tuple: \"22295\"\n    imsi_prefix_xpattern: \"22295123\"\n  }\n"
        "  carrier_attribute {\n    mccmnc_tuple: \"22294\"\n  }\n}\n"
        "carrier_id {\n  canonical_id: 3011\n  carrier_name: \"Two Plans\"\n"
        "  carrier_attribute {\n    mccmnc_tuple: \"22275\"\n  }\n}\n"
        "carrier_id {\n  canonical_id: 3020\n  carrier_name: \"Dual Stack\"\n"
        "  carrier_attribute {\n    mccmnc_tuple: \"22276\"\n  }\n}\n"
        "carrier_id {\n  canonical_id: 3010\n  carrier_name: \"Own APN Unusable\"\n"
        "  carrier_attribute {\n    mccmnc_tuple: \"22271\"\n  }\n}\n"
        "carrier_id {\n  canonical_id: 3005\n  carrier_name: \"GID on Stock Network\"\n"
        "  carrier_attribute {\n    mccmnc_tuple: \"22210\"\n    gid1: \"ee\"\n  }\n}\n"
        "carrier_id {\n  canonical_id: 3030\n  carrier_name: \"GID of Stock Row\"\n"
        "  carrier_attribute {\n    mccmnc_tuple: \"22277\"\n    gid1: \"3d\"\n  }\n}\n");

    for (int i = 0; i < 120; i++)
    {
        n += (size_t)snprintf(buf + n, sizeof(buf) - n,
            "carrier_id {\n  canonical_id: %d\n  carrier_name: \"Filler\"\n"
            "  carrier_attribute {\n    mccmnc_tuple: \"999%03d\"\n  }\n}\n", 4000 + i, i);
    }
    return buf;
}

int main(void)
{
    char dir[] = "/tmp/carrier-test-XXXXXX";
    assert(mkdtemp(dir));
    assert(chdir(dir) == 0);
    assert(mkdir("config", 0755) == 0);

    write_text("stock.xml", k_stock);
    write_text("config/0.xml", k_default_config);
    write_text("config/284.xml", k_config_attach_bearer);
    write_text("config/729.xml", k_config_own_apn);
    write_text("config/50.xml", k_config_real_ims);

    /* A guard, not a detail: a truncated download must never replace the list. */
    assert(carrier_list_generate("carrier_id {\n}\n", k_apns, strlen(k_apns), "stock.xml", "db.xml", "apns.tsv") == -1);
    assert(access("db.xml", F_OK) != 0);

    assert(carrier_list_generate(build_textpb(), k_apns, strlen(k_apns), "stock.xml", "db.xml", "apns.tsv") == 0);

    /* Stock rows stay byte-identical, including repeated vendor_ids and limited rows. */
    const char *db = read_text("db.xml");
    assert(strncmp(db, k_stock, strlen(k_stock) - strlen("</rows>\n")) == 0);
    assert(strstr(db, "A&amp;B &lt;Mobile&gt;"));
    assert(!strstr(db, "Vodafone Dup"));
    assert(!strstr(db, "SPN MVNO"));
    assert(strstr(db, "<mnc>053</mnc>"));

    /* A stock carrier gets a line per row Android has an APN for, keyed id:mcc:mnc:gid. */
    const char *tsv = read_text("apns.tsv");
    assert(has_line(tsv, "72:222:74:\t"));
    assert(!has_line(tsv, "72:222:72:"));
    assert(!has_line(tsv, "72\t"));
    assert(has_line(tsv, "77:222:77:\t"));
    assert(has_line(tsv, "77:222:77:3D\t"));
    assert(!has_line(tsv, "27:"));

    /* The GID decides, and the network's own row catches everything else. */
    assert(carrier_lookup_find_id("db.xml", "222", "10", "04ff") == BT_ID);
    assert(carrier_lookup_find_id("db.xml", "222", "10", "ffff") == VOD_ID);
    assert(carrier_lookup_find_id("db.xml", "222", "10", NULL) == VOD_ID);
    assert(carrier_lookup_find_id("db.xml", "222", "010", "") == VOD_ID);
    assert(carrier_lookup_find_id("db.xml", "222", "53", "434f4f50ffffffffff") == COOP_ID);

    /* A new GID row must not take a SIM away from the stock config it has today. */
    assert(carrier_lookup_find_id("db.xml", "222", "10", "ee12") == VOD_ID);
    assert(carrier_lookup_find_id("db.xml", "222", "77", "3dff") == 77);

    /* A row limited to an IMSI range or a GID isn't the network. */
    assert(carrier_lookup_find_id("db.xml", "208", "09", NULL) == -1);
    assert(carrier_lookup_find_id("db.xml", "222", "98", "ab12") == AMP_ID);
    assert(carrier_lookup_find_id("db.xml", "222", "98", "ef") == -1);
    assert(carrier_lookup_find_id("db.xml", "222", "96", NULL) == -1);
    assert(carrier_lookup_find_id("db.xml", "222", "95", NULL) == -1);
    assert(carrier_lookup_find_id("db.xml", "222", "94", NULL) == AOSP_ID_BASE + 3004);

    /* New carrier: stock default plus Android APNs, with services ahead of the aliases. */
    assert(carrier_profile_build(COOP_ID, NULL, NULL, NULL, "config", "apns.tsv", "coop.xml", NULL, 0, 0) == 0);
    const char *coop = read_text("coop.xml");
    assert(strstr(coop, "<Name>WEB CoopVoce</Name>"));
    assert(strstr(coop, "<APN>internet.coopvoce.it</APN>"));
    assert(strstr(coop, "<APN>message.coopvoce.it</APN>"));
    assert(strstr(coop, "<APN>ims</APN>"));
    assert(strstr(coop, "<Name>vvm</Name>"));

    /* The aliases these services replace are gone, and the services come before the rest. */
    assert(strstr(coop, "<Name>ims</Name>") < strstr(coop, "<Name>vvm</Name>"));
    assert(strstr(coop, "<Name>mms</Name>") < strstr(coop, "<Name>ims</Name>"));
    assert(!strstr(strstr(coop, "<Name>ims</Name>") + 1, "<Name>ims</Name>"));
    assert(!strstr(strstr(coop, "<Name>mms</Name>") + 1, "<Name>mms</Name>"));

    /* One namespace declaration: the data service's parser never saw a copied one. */
    assert(!strstr(strstr(coop, "xmlns=") + 1, "xmlns="));

    /* An unchanged profile keeps its timestamp. */
    struct stat before, after;
    assert(stat("coop.xml", &before) == 0);
    sleep(1);
    assert(carrier_profile_build(COOP_ID, NULL, NULL, NULL, "config", "apns.tsv", "coop.xml", NULL, 0, 0) == 0);
    assert(stat("coop.xml", &after) == 0);
    assert(before.st_mtime == after.st_mtime);

    /* A carrier flagged ims-ipv6 (TBayTel) requests the ims PDN IPv6-only; NULL keeps IPv4v6. */
    assert(service_type_is(read_text("coop.xml"), "ims", "IPv4v6"));
    assert(carrier_profile_build(COOP_ID, NULL, NULL, NULL, "config", "apns.tsv", "coop6.xml", "IPv6", 0, 0) == 0);
    assert(service_type_is(read_text("coop6.xml"), "ims", "IPv6"));

    /* ims-signalling (TBayTel) adds the signalling request to the unfiltered IMSConfiguration too,
       once even when rebuilt from its own output. */
    assert(service_count(read_text("coop.xml"), "ims", "<RequestSignallingBearerViaPCO>") == 1);
    assert(carrier_profile_build(COOP_ID, NULL, NULL, NULL, "config", "apns.tsv", "coops.xml", NULL, 1, 0) == 0);
    assert(service_count(read_text("coops.xml"), "ims", "<RequestSignallingBearerViaPCO>") == 2);
    assert(carrier_profile_build(COOP_ID, NULL, NULL, NULL, "config", "apns.tsv", "coops.xml", NULL, 1, 0) == 0);
    assert(service_count(read_text("coops.xml"), "ims", "<RequestSignallingBearerViaPCO>") == 2);

    /* Built from the stock config again, as each build does (carrier_publish.c drops our link first), the request is gone. */
    assert(carrier_profile_build(COOP_ID, NULL, NULL, NULL, "config", "apns.tsv", "coops.xml", NULL, 0, 0) == 0);
    assert(service_count(read_text("coops.xml"), "ims", "<RequestSignallingBearerViaPCO>") == 1);

    /* ims-without-data sets the ims service's NotRoaming, and only a change rewrites the file. */
    assert(strstr(read_text("coop.xml"), "<NotRoaming>AllowIfDataServicesEnabledOrVoLTECallActive</NotRoaming>"));
    assert(carrier_profile_set_data_gate("coop.xml", 0) == 0);
    assert(carrier_profile_set_data_gate("coop.xml", 1) == 1);
    assert(strstr(read_text("coop.xml"), "<NotRoaming>Allow</NotRoaming>"));
    assert(strstr(read_text("coop.xml"), "<Roaming>AllowIfDataRoamingEnabledOrVoLTECallActive</Roaming>"));
    assert(carrier_profile_set_data_gate("coop.xml", 1) == 0);
    assert(carrier_profile_set_data_gate("coop.xml", 0) == 1);
    assert(strstr(read_text("coop.xml"), "<NotRoaming>AllowIfDataServicesEnabledOrVoLTECallActive</NotRoaming>"));
    assert(carrier_profile_set_data_gate("missing.xml", 1) == -1);

    /* Off, or on with no gateway, only turns an existing ePDG block's SupportedService off. */
    const char *gw[] = {"198.51.100.7", "198.51.100.8"};
    write_text("epdg.xml",
               "<?xml version=\"1.0\"?>\n<CarrierConfiguration><CarrierDataConfiguration><ServiceConfiguration>"
               "<Name>ims</Name><EPDGConfiguration><SupportedService>true</SupportedService><IDR>aW1z</IDR>"
               "</EPDGConfiguration></ServiceConfiguration></CarrierDataConfiguration></CarrierConfiguration>\n");
    assert(carrier_profile_set_epdg("epdg.xml", 1, 0, gw, 0) == 1);
    assert(strstr(read_text("epdg.xml"), "<SupportedService>false</SupportedService>"));
    assert(strstr(read_text("epdg.xml"), "<IDR>aW1z</IDR>"));
    assert(carrier_profile_set_epdg("epdg.xml", 0, 0, gw, 2) == 0);
    assert(carrier_profile_set_epdg("coop.xml", 0, 0, NULL, 0) == 0);
    assert(carrier_profile_set_epdg("missing.xml", 0, 0, NULL, 0) == -1);
    assert(carrier_profile_set_epdg("missing.xml", 1, 0, gw, 2) == -1);

    /* On with gateways: an ims service with no block gets the generic one, in the profile's namespace. */
    write_text("epdg.xml",
               "<?xml version=\"1.0\"?>\n<CarrierConfiguration xmlns=\"http://www.rim.com/CarrierConfig/2012-01\">"
               "<CarrierDataConfiguration><ServiceConfiguration><Name>ims</Name><AlwaysOn>false</AlwaysOn>"
               "</ServiceConfiguration></CarrierDataConfiguration></CarrierConfiguration>\n");
    assert(carrier_profile_set_epdg("epdg.xml", 1, 0, gw, 2) == 1);
    const char *ep = read_text("epdg.xml");
    assert(count_of(ep, "xmlns") == 1);
    assert(count_of(ep, "<EPDGConfiguration>") == 1);
    assert(strstr(ep, "<AlwaysOn>false</AlwaysOn>") < strstr(ep, "<EPDGConfiguration>"));
    assert(strstr(ep, "<SupportedService>true</SupportedService>"));
    assert(strstr(ep, "<AccessConfiguration>WifiOrCellular</AccessConfiguration>"));
    assert(strstr(ep, "<gwPerimeter>global</gwPerimeter>") < strstr(ep, "<gwIp>198.51.100.7</gwIp>"));
    assert(strstr(ep, "<gwIp>198.51.100.7</gwIp>") < strstr(ep, "<gwIp>198.51.100.8</gwIp>"));
    assert(strstr(ep, "<gwIp>198.51.100.8</gwIp>") < strstr(ep, "<gwReqIdType>"));
    assert(count_of(ep, "<ikeProposals>") == 12);
    assert(count_of(ep, "<ipsecProposals>") == 4);
    /* Telus/Koodo's mixed proposal: hash sha1 with prf sha256. */
    assert(strstr(ep, "<cipher>aes-128</cipher>\n            <hash>sha1</hash>\n            <prf>sha256</prf>"));
    assert(carrier_profile_set_epdg("epdg.xml", 1, 0, gw, 2) == 0);

    /* PFS (Telus): pfsFlag true, DH14 on every ESP proposal, Telus's 7200 s IPsec lifetime after epdgType. */
    assert(carrier_profile_set_epdg("epdg.xml", 1, 1, gw, 2) == 1);
    ep = read_text("epdg.xml");
    assert(strstr(ep, "<pfsFlag>true</pfsFlag>"));
    assert(count_of(ep, "<dhgroup>14</dhgroup>") == 6 + 4);
    assert(strstr(ep, "<hash>sha1</hash>\n            <dhgroup>14</dhgroup>\n          </ipsecProposals>"));
    assert(strstr(ep, "<epdgType>verizon-cisco</epdgType>\n          <ipseclt>7200</ipseclt>\n          <ikeProposals>"));
    assert(carrier_profile_set_epdg("epdg.xml", 1, 1, gw, 2) == 0);
    assert(carrier_profile_set_epdg("epdg.xml", 1, 0, gw, 2) == 1);
    assert(strstr(read_text("epdg.xml"), "<pfsFlag>false</pfsFlag>"));
    assert(!strstr(read_text("epdg.xml"), "ipseclt"));

    /* Off keeps the gateways and turns the block off. */
    assert(carrier_profile_set_epdg("epdg.xml", 0, 0, gw, 2) == 1);
    assert(strstr(read_text("epdg.xml"), "<SupportedService>false</SupportedService>"));
    assert(strstr(read_text("epdg.xml"), "<gwIp>198.51.100.8</gwIp>"));
    assert(carrier_profile_set_epdg("epdg.xml", 1, 0, gw, 2) == 1);
    assert(strstr(read_text("epdg.xml"), "<SupportedService>true</SupportedService>"));

    /* An old hand-written block is replaced in place by the generic one with the new gateway. */
    write_text("epdg.xml",
               "<?xml version=\"1.0\"?>\n<CarrierConfiguration><CarrierDataConfiguration><ServiceConfiguration>"
               "<Name>ims</Name><EPDGConfiguration><SupportedService>true</SupportedService><IDR>aW1z</IDR>"
               "<AccessConfiguration>WifiAndCellular</AccessConfiguration>"
               "<VPNConfiguration><gwPerimeter>global</gwPerimeter><gwIp>207.219.233.33</gwIp>"
               "<ikeProposals><cipher>aes-128</cipher><hash>sha1</hash><prf>sha256</prf><dhgroup>14</dhgroup>"
               "</ikeProposals></VPNConfiguration></EPDGConfiguration><Tail/></ServiceConfiguration>"
               "</CarrierDataConfiguration></CarrierConfiguration>\n");
    assert(carrier_profile_set_epdg("epdg.xml", 1, 0, gw + 1, 1) == 1);
    ep = read_text("epdg.xml");
    assert(!strstr(ep, "207.219.233.33"));
    assert(strstr(ep, "<AccessConfiguration>WifiOrCellular</AccessConfiguration>"));
    assert(!strstr(ep, "WifiAndCellular"));
    assert(count_of(ep, "<gwIp>") == 1 && strstr(ep, "<gwIp>198.51.100.8</gwIp>"));
    assert(count_of(ep, "<ikeProposals>") == 12);
    assert(strstr(ep, "</EPDGConfiguration>") < strstr(ep, "<Tail/>"));

    /* No ims service: nothing to do. */
    write_text("epdg.xml",
               "<?xml version=\"1.0\"?>\n<CarrierConfiguration><CarrierDataConfiguration><ServiceConfiguration>"
               "<Name>internet</Name></ServiceConfiguration></CarrierDataConfiguration></CarrierConfiguration>\n");
    assert(carrier_profile_set_epdg("epdg.xml", 1, 0, gw, 2) == 0);
    assert(!strstr(read_text("epdg.xml"), "EPDG"));

    /* Credentials arrive through XML, so they must be escaped going back out. */
    assert(carrier_profile_build(AMP_ID, NULL, NULL, NULL, "config", "apns.tsv", "amp.xml", NULL, 0, 0) == 0);
    const char *amp = read_text("amp.xml");
    assert(strstr(amp, "<Username>u&amp;1</Username>"));
    assert(strstr(amp, "<Password>p&lt;2</Password>"));

    /* No usable APN is left empty for the user, never guessed, and can still be edited. */
    assert(carrier_profile_build(BAD_APN_ID, NULL, NULL, NULL, "config", "apns.tsv", "bad.xml", NULL, 0, 0) == 0);
    const char *bad = read_text("bad.xml");
    assert(strstr(bad, "<APN/>") || strstr(bad, "<APN></APN>"));
    assert(!strstr(bad, "bad apn"));
    assert(strstr(bad, "<APN>ims</APN>"));
    assert(strstr(bad, "<AppModifiable>true</AppModifiable>"));

    /* Once the profile is linked over its stock path, a rebuild must not stack the APNs. */
    char link_path[64];
    snprintf(link_path, sizeof(link_path), "config/%d.xml", AMP_ID);
    assert(symlink("../amp.xml", link_path) == 0);
    assert(carrier_profile_build(AMP_ID, NULL, NULL, NULL, "config", "apns.tsv", "amp.xml", NULL, 0, 0) == 0);
    amp = read_text("amp.xml");
    assert(!strstr(strstr(amp, "<Authentication>") + 1, "<Authentication>"));

    /* The network's own APN is used, not a virtual operator's on the same network. */
    assert(carrier_profile_build(AOSP_ID_BASE + 3002, NULL, NULL, NULL, "config", "apns.tsv", "host.xml", NULL, 0, 0) == 0);
    assert(strstr(read_text("host.xml"), "<APN>host.net</APN>"));

    /* A stock bearer named ims is replaced, and internet takes over the LTE attach. */
    assert(carrier_profile_build(VOD_ID, "222", "10", "", "config", "apns.tsv", "vod.xml", NULL, 0, 0) == 0);
    const char *vod = read_text("vod.xml");
    assert(strstr(vod, "<APN>vod.android</APN>"));
    assert(!strstr(vod, "mobile.vodafone.it"));
    assert(strstr(vod, "<Name>Stock</Name>"));
    assert(strstr(vod, "<APN>ims</APN>"));
    assert(strstr(vod, "<RequestPCSCFViaPCO>"));
    const char *internet = strstr(vod, "<Name>internet</Name>");
    assert(internet && strstr(internet, "<LTEAttachService>true</LTEAttachService>"));
    assert(strstr(vod, "<LTEAttachService>") == strstr(internet, "<LTEAttachService>"));
    assert(strstr(internet, "<AlwaysOn>") < strstr(internet, "<AppModifiable>"));
    assert(strstr(internet, "<AppModifiable>") < strstr(internet, "<LTEAttachService>"));
    assert(!strstr(strstr(vod, "<Name>ims</Name>") + 1, "<Name>ims</Name>"));

    /* As Telekom DE ships: an attach service with no APN, which lands on ims. Our ims takes the attach. */
    write_text("config/80.xml", CONFIG_HEAD
        "<ServiceConfiguration><Name>lte_admin</Name><AlwaysOn>true</AlwaysOn><LTEAttachService>true</LTEAttachService>"
        "<RadioAccessTechnology><APN/></RadioAccessTechnology></ServiceConfiguration>"
        INTERNET_SERVICE
        "<ServiceConfigurationAlias><Name>mms</Name><Reference>internet</Reference></ServiceConfigurationAlias>"
        CONFIG_TAIL);
    assert(carrier_profile_build(80, NULL, NULL, NULL, "config", "apns.tsv", "admin.xml", NULL, 0, 0) == 0);
    const char *admin = read_text("admin.xml");
    assert(!strstr(admin, "<ServiceConfiguration><Name>lte_admin</Name>"));
    assert(strstr(admin, "<Name>lte_admin</Name>\n      <Reference>ims</Reference>"));
    const char *ims = strstr(admin, "<ServiceConfiguration>\n      <Name>ims</Name>");
    const char *ims_end = ims ? strstr(ims, "</ServiceConfiguration>") : NULL;
    const char *attach = strstr(admin, "<LTEAttachService>");
    assert(ims && attach > ims && attach < ims_end);
    assert(!strstr(attach + 1, "<LTEAttachService>"));
    assert(strstr(ims, "<AlwaysOn>true</AlwaysOn>") < ims_end);
    assert(strstr(ims, "<AlwaysOn>") < attach);
    assert(!strstr(admin, "<Connectivity>"));
    assert(strstr(ims, "<RequestPCSCFViaPCO>true</RequestPCSCFViaPCO>") < ims_end);

    /* An lte_admin with its own APN is the carrier's choice and stays. */
    write_text("config/81.xml", CONFIG_HEAD
        "<ServiceConfiguration><Name>lte_admin</Name><LTEAttachService>true</LTEAttachService>"
        "<RadioAccessTechnology><APN>attach.net</APN></RadioAccessTechnology></ServiceConfiguration>"
        INTERNET_SERVICE CONFIG_TAIL);
    assert(carrier_profile_build(81, NULL, NULL, NULL, "config", "apns.tsv", "admin2.xml", NULL, 0, 0) == 0);
    admin = read_text("admin2.xml");
    assert(strstr(admin, "<APN>attach.net</APN>"));
    assert(!strstr(strstr(admin, "<Name>internet</Name>"), "<LTEAttachService>"));

    /* The Android APN replaces the stock one, and the stock login leaves with it. */
    write_text("config/60.xml", CONFIG_HEAD
        "<ServiceConfiguration><Name>internet</Name><RadioAccessTechnology><APN>old.net</APN>"
        "<Authentication><PAP><Username>old</Username><Password>old</Password></PAP></Authentication>"
        "</RadioAccessTechnology></ServiceConfiguration>" CONFIG_TAIL);
    assert(carrier_profile_build(60, "222", "60", "", "config", "apns.tsv", "login.xml", NULL, 0, 0) == 0);
    const char *login = read_text("login.xml");
    assert(strstr(login, "<APN>fresh.net</APN>"));
    assert(!strstr(login, "Authentication"));

    /* Stock stays when Android has only unusable APNs for the SIM's row, or no exact GID match. */
    const char *stock_apn = CONFIG_HEAD
        "<ServiceConfiguration><Name>internet</Name><RadioAccessTechnology><APN>stock.net</APN>"
        "</RadioAccessTechnology></ServiceConfiguration>" CONFIG_TAIL;
    write_text("config/61.xml", stock_apn);
    write_text("config/62.xml", stock_apn);
    write_text("config/27.xml", stock_apn);
    assert(carrier_profile_build(62, "222", "63", "", "config", "apns.tsv", "unusable.xml", NULL, 0, 0) == 0);
    assert(strstr(read_text("unusable.xml"), "<APN>stock.net</APN>"));
    write_text("config/71.xml", stock_apn);
    write_text("config/72.xml", stock_apn);
    assert(carrier_profile_build(71, "222", "71", "", "config", "apns.tsv", "own-v6.xml", NULL, 0, 0) == 0);
    assert(strstr(read_text("own-v6.xml"), "<APN>stock.net</APN>"));

    /* A stock carrier's rows can be different networks: each SIM takes its own row's APN, and a row
       Android has nothing for keeps stock. */
    assert(carrier_profile_build(61, "222", "61", "", "config", "apns.tsv", "first.xml", NULL, 0, 0) == 0);
    assert(strstr(read_text("first.xml"), "<APN>first.net</APN>"));
    assert(carrier_profile_build(61, "222", "62", "", "config", "apns.tsv", "second.xml", NULL, 0, 0) == 0);
    assert(strstr(read_text("second.xml"), "<APN>second.net</APN>"));
    assert(carrier_profile_build(72, "222", "74", "", "config", "apns.tsv", "odd.xml", NULL, 0, 0) == 0);
    assert(strstr(read_text("odd.xml"), "<APN>someone.net</APN>"));
    assert(carrier_profile_build(72, "222", "72", "", "config", "apns.tsv", "odd2.xml", NULL, 0, 0) == 0);
    assert(strstr(read_text("odd2.xml"), "<APN>stock.net</APN>"));

    /* As Bell ships: a network row and a GID row, each its own Android carrier. The longest GID the
       SIM starts with wins, as in the carrier lookup. */
    write_text("config/77.xml", stock_apn);
    assert(carrier_profile_build(77, "222", "77", "3dff", "config", "apns.tsv", "bell-gid.xml", NULL, 0, 0) == 0);
    assert(strstr(read_text("bell-gid.xml"), "<APN>gid.net</APN>"));
    assert(carrier_profile_build(77, "222", "077", "42", "config", "apns.tsv", "bell-other.xml", NULL, 0, 0) == 0);
    assert(strstr(read_text("bell-other.xml"), "<APN>plain.net</APN>"));
    assert(carrier_profile_build(77, "222", "77", NULL, "config", "apns.tsv", "bell-none.xml", NULL, 0, 0) == 0);
    assert(strstr(read_text("bell-none.xml"), "<APN>plain.net</APN>"));

    /* A table from before the row keys has only plain id lines, which still apply; a matching row line
       beats one. */
    write_text("old.tsv", "72\t\tlegacy.net\t\t\t\t\t\t\n");
    assert(carrier_profile_build(72, "222", "72", "", "config", "old.tsv", "legacy.xml", NULL, 0, 0) == 0);
    assert(strstr(read_text("legacy.xml"), "<APN>legacy.net</APN>"));
    write_text("mixed.tsv", "72\t\tlegacy.net\t\t\t\t\t\t\n72:222:72:\t\trow.net\t\t\t\t\t\t\n");
    assert(carrier_profile_build(72, "222", "72", "", "config", "mixed.tsv", "mixed.xml", NULL, 0, 0) == 0);
    assert(strstr(read_text("mixed.xml"), "<APN>row.net</APN>"));
    assert(carrier_profile_build(72, "222", "73", "", "config", "mixed.tsv", "mixed2.xml", NULL, 0, 0) == 0);
    assert(strstr(read_text("mixed2.xml"), "<APN>legacy.net</APN>"));

    /* Android lists one APN per plan: a stock APN among them stays, any other stock APN is replaced. */
    write_text("config/75.xml", CONFIG_HEAD
        "<ServiceConfiguration><Name>internet</Name><RadioAccessTechnology><APN>WEB2</APN>"
        "<Authentication><PAP><Username>s</Username><Password>s</Password></PAP></Authentication>"
        "</RadioAccessTechnology></ServiceConfiguration>" CONFIG_TAIL);
    assert(carrier_profile_build(75, "222", "75", "", "config", "apns.tsv", "plans.xml", NULL, 0, 0) == 0);
    assert(strstr(read_text("plans.xml"), "<APN>WEB2</APN>"));
    assert(strstr(read_text("plans.xml"), "<Username>s</Username>"));
    write_text("config/75.xml", stock_apn);
    assert(carrier_profile_build(75, "222", "75", "", "config", "apns.tsv", "plans.xml", NULL, 0, 0) == 0);
    assert(strstr(read_text("plans.xml"), "<APN>web1</APN>"));
    assert(carrier_profile_build(BT_ID, "222", "10", "04ff", "config", "apns.tsv", "gid.xml", NULL, 0, 0) == 0);
    assert(strstr(read_text("gid.xml"), "<APN>stock.net</APN>"));

    /* A carrier's own IMS APN survives the replacement, with no attach move it didn't ask for. */
    assert(carrier_profile_build(729, NULL, NULL, NULL, "config", "apns.tsv", "own.xml", NULL, 0, 0) == 0);
    const char *own = read_text("own.xml");
    assert(strstr(own, "<APN>vzwims</APN>"));
    assert(strstr(own, "<RequestPCSCFViaPCO>"));
    assert(!strstr(own, "<LTEAttachService>"));

    /* A config that forbids APN changes is opened up, in the place stock configs put it. */
    write_text("config/48.xml", CONFIG_HEAD
        "<ServiceConfiguration><Name>internet</Name><AppModifiable>false</AppModifiable></ServiceConfiguration>"
        CONFIG_TAIL);
    assert(carrier_profile_build(48, NULL, NULL, NULL, "config", "apns.tsv", "locked.xml", NULL, 0, 0) == 0);
    assert(strstr(read_text("locked.xml"), "<AppModifiable>true</AppModifiable>"));

    /* Android asks for IPv4v6 on this APN, so the internet service must too, even where stock has no type. */
    assert(carrier_profile_build(AOSP_ID_BASE + 3020, NULL, NULL, NULL, "config", "apns.tsv", "dual.xml", NULL, 0, 0) == 0);
    assert(service_type_is(read_text("dual.xml"), "internet", "IPv4v6"));
    assert(strstr(read_text("dual.xml"), "<NetworkInterfaceConfiguration>") < strstr(read_text("dual.xml"), "<RadioAccessTechnology>"));

    /*
     * Only IPV4V6 with a different APN name changes stock's IPv4. IP does not, nor does a file from
     * before the column, a stock APN that stays, or a pick that only respells the stock name.
     */
    write_text("proto.tsv",
        "90\tx\tdual.net\t\t\t\t\t\tIPV4V6\n"
        "91\tx\tsingle.net\t\t\t\t\t\tIP\n"
        "92\tx\told.net\t\t\t\t\t\n"
        "93\tx\tdual.net,stock.net\t\t\t\t\t\tIPV4V6\n"
        "94\tx\tStock.Net\t\t\t\t\t\tIPV4V6\n");
    for (int id = 90; id <= 94; id++)
    {
        char path[64], out[64];
        snprintf(path, sizeof(path), "config/%d.xml", id);
        snprintf(out, sizeof(out), "proto-%d.xml", id);
        write_text(path, CONFIG_HEAD IPV4_INTERNET CONFIG_TAIL);
        assert(carrier_profile_build(id, NULL, NULL, NULL, "config", "proto.tsv", out, NULL, 0, 0) == 0);

        const char *xml = read_text(out);
        assert(service_type_is(xml, "internet", "IPv4v6") == (id == 90));
        assert(service_type_is(xml, "internet", "IPv4") == (id != 90));
    }

    /* A real IMS service stays exactly as shipped. */
    assert(carrier_profile_build(50, NULL, NULL, NULL, "config", "apns.tsv", "real.xml", NULL, 0, 0) == 0);
    const char *real = read_text("real.xml");
    assert(strstr(real, "<APN>carrier-ims</APN>"));
    assert(!strstr(real, "ProtectRouting"));

    /* A carrier nobody knows the APN of still gets a profile. */
    assert(carrier_profile_build(999, NULL, NULL, NULL, "config", "apns.tsv", "unknown.xml", NULL, 0, 0) == 0);

    /* Only a missing stock default leaves nothing to build from. */
    assert(unlink("config/0.xml") == 0);
    assert(carrier_profile_build(999, NULL, NULL, NULL, "config", "apns.tsv", "none.xml", NULL, 0, 0) == -1);

    printf("carrier tests passed\n");
    return 0;
}
