#include "carrier_profile.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

#include <libxml/parser.h>
#include <libxml/tree.h>

#define RIM_CARRIER_NS "http://www.rim.com/CarrierConfig/2012-01"

/* Service templates for the mms and ims services, from a working VoLTE profile. */
static const char k_service_templates[] =
    "<templates xmlns=\"" RIM_CARRIER_NS "\">"
    "<ServiceConfiguration>"
    "<Name>mms</Name>"
    "<Description>Configuration for mms data</Description>"
    "<NetworkInterfaceConfiguration><IPConfiguration><Type>IPv4</Type></IPConfiguration></NetworkInterfaceConfiguration>"
    "<BearerManagementTimer/>"
    "<RadioAccessTechnology><APN></APN></RadioAccessTechnology>"
    "</ServiceConfiguration>"
    "<ServiceConfiguration>"
    "<Name>ims</Name>"
    "<Description>Configuration for IMS data for VoLTE-capable devices</Description>"
    "<Connectivity>"
    "<NotRoaming>AllowIfDataServicesEnabledOrVoLTECallActive</NotRoaming>"
    "<Roaming>AllowIfDataRoamingEnabledOrVoLTECallActive</Roaming>"
    "</Connectivity>"
    "<AlwaysOn>false</AlwaysOn>"
    "<NetworkInterfaceConfiguration><IPConfiguration>"
    "<Type>IPv4v6</Type><ProtectRouting>true</ProtectRouting><DisableDAD>true</DisableDAD>"
    "</IPConfiguration></NetworkInterfaceConfiguration>"
    "<BearerManagementTimer><KeepAlive>0</KeepAlive></BearerManagementTimer>"
    "<RadioAccessTechnology><APN>ims</APN></RadioAccessTechnology>"
    "<IMSConfiguration>"
    "<NetworkServiceFilter>3GPP</NetworkServiceFilter>"
    "<RequestPCSCFViaPCO>true</RequestPCSCFViaPCO>"
    "<RequestSignallingBearerViaPCO>true</RequestSignallingBearerViaPCO>"
    "</IMSConfiguration>"
    "<IMSConfiguration><RequestPCSCFViaPCO>true</RequestPCSCFViaPCO></IMSConfiguration>"
    "</ServiceConfiguration>"
    "</templates>";

typedef struct
{
    char name[64];
    char apn[256];
    char user[128];
    char password[128];
    char mms_apn[256];
    char mms_user[128];
    char mms_password[128];
    char protocol[16];
} carrier_apns_t;

static xmlNodePtr find_child(xmlNodePtr parent, const char *name)
{
    for (xmlNodePtr n = parent->children; n; n = n->next)
    {
        if (n->type == XML_ELEMENT_NODE && xmlStrcmp(n->name, (const xmlChar *)name) == 0)
            return n;
    }
    return NULL;
}

/* The element of this kind under parent whose <Name> is name. */
static xmlNodePtr find_named(xmlNodePtr parent, const char *kind, const char *name)
{
    for (xmlNodePtr n = parent->children; n; n = n->next)
    {
        if (n->type != XML_ELEMENT_NODE || xmlStrcmp(n->name, (const xmlChar *)kind) != 0)
            continue;

        xmlNodePtr name_node = find_child(n, "Name");
        xmlChar *text = name_node ? xmlNodeGetContent(name_node) : NULL;
        int match = text && xmlStrcmp(text, (const xmlChar *)name) == 0;
        xmlFree(text);
        if (match)
            return n;
    }
    return NULL;
}

static void set_text(xmlDocPtr doc, xmlNodePtr node, const char *value)
{
    xmlChar *escaped = xmlEncodeSpecialChars(doc, (const xmlChar *)value);
    xmlNodeSetContent(node, escaped);
    xmlFree(escaped);
}

static void use_namespace(xmlNodePtr node, xmlNsPtr ns)
{
    for (; node; node = node->next)
    {
        if (node->type == XML_ELEMENT_NODE)
        {
            node->ns = ns;
            use_namespace(node->children, ns);
        }
    }
}

/* Replaces the name's alias, then places the service with the others, ahead of the aliases. */
static void add_service(xmlDocPtr doc, xmlNodePtr data, xmlDocPtr templates, const char *name)
{
    xmlNodePtr alias = find_named(data, "ServiceConfigurationAlias", name);
    if (alias)
    {
        xmlUnlinkNode(alias);
        xmlFreeNode(alias);
    }

    xmlNodePtr source = find_named(xmlDocGetRootElement(templates), "ServiceConfiguration", name);
    xmlNodePtr copy = source ? xmlDocCopyNode(source, doc, 1) : NULL;
    if (!copy)
        return;

    /* Profiles the data service reads declare one namespace: the copy takes the profile's. */
    xmlFreeNsList(copy->nsDef);
    copy->nsDef = NULL;
    copy->ns = data->ns;
    use_namespace(copy->children, data->ns);

    xmlNodePtr first_alias = find_child(data, "ServiceConfigurationAlias");
    if (first_alias)
        xmlAddPrevSibling(first_alias, copy);
    else
        xmlAddChild(data, copy);
}

static void remove_child(xmlNodePtr parent, const char *name)
{
    xmlNodePtr child = find_child(parent, name);
    if (child)
    {
        xmlUnlinkNode(child);
        xmlFreeNode(child);
    }
}

static void set_service_apn(xmlDocPtr doc, xmlNodePtr service, const char *apn, const char *user, const char *password)
{
    xmlNodePtr rat = service ? find_child(service, "RadioAccessTechnology") : NULL;
    xmlNodePtr apn_node = rat ? find_child(rat, "APN") : NULL;
    if (!apn_node)
        return;

    /* A stock login or proxy belongs to the stock APN and would be wrong for a different one. */
    xmlChar *old_apn = xmlNodeGetContent(apn_node);
    int apn_changed = !old_apn || xmlStrcmp(old_apn, (const xmlChar *)apn) != 0;
    int has_login = user[0] != '\0' || password[0] != '\0';
    xmlFree(old_apn);

    if (apn_changed || has_login)
        remove_child(rat, "Authentication");
    if (apn_changed)
    {
        remove_child(rat, "HttpProxyV4");
        remove_child(service, "HttpProxyV4");
    }

    set_text(doc, apn_node, apn);

    if (has_login)
    {
        /* PAP is the only method any stock config uses. */
        xmlNodePtr auth = xmlNewChild(rat, apn_node->ns, (const xmlChar *)"Authentication", NULL);
        xmlNodePtr pap = xmlNewChild(auth, apn_node->ns, (const xmlChar *)"PAP", NULL);
        set_text(doc, xmlNewChild(pap, apn_node->ns, (const xmlChar *)"Username", NULL), user);
        set_text(doc, xmlNewChild(pap, apn_node->ns, (const xmlChar *)"Password", NULL), password);
    }
}

/*
 * list is the Android pick, then the carrier's other Android APNs. A stock APN found among them is kept
 * as it is; otherwise the pick replaces it. Returns 0 when nothing was set, 1 when the pick was set under
 * the stock name, 2 when the name differs.
 */
static int set_listed_apn(xmlDocPtr doc, xmlNodePtr service, const char *list, const char *user, const char *password)
{
    xmlNodePtr rat = service ? find_child(service, "RadioAccessTechnology") : NULL;
    xmlNodePtr apn_node = rat ? find_child(rat, "APN") : NULL;
    xmlChar *stock = apn_node ? xmlNodeGetContent(apn_node) : NULL;
    size_t stock_len = stock ? strlen((const char *)stock) : 0;
    char first[128];
    snprintf(first, sizeof(first), "%.*s", (int)strcspn(list, ","), list);

    /* Stock equal to the pick still takes the pick, with Android's login and spelling. */
    int renamed = !stock || strcasecmp(first, (const char *)stock) != 0;
    int keep = 0;
    if (stock_len && renamed)
    {
        for (const char *p = list + strcspn(list, ","); *p && !keep; p += strcspn(p, ","))
        {
            p++;
            keep = strcspn(p, ",") == stock_len && strncasecmp(p, (const char *)stock, stock_len) == 0;
        }
    }
    xmlFree(stock);

    int set = !keep && apn_node;
    if (set)
        set_service_apn(doc, service, first, user, password);
    return set ? 1 + renamed : 0;
}

static void set_ip_type(xmlDocPtr doc, xmlNodePtr service, const char *type)
{
    xmlNodePtr nic = find_child(service, "NetworkInterfaceConfiguration");
    if (!nic)
    {
        /* Stock configs keep it ahead of the bearer and radio settings. */
        xmlNodePtr before = find_child(service, "BearerManagementTimer");
        before = before ? before : find_child(service, "RadioAccessTechnology");
        nic = xmlNewNode(service->ns, (const xmlChar *)"NetworkInterfaceConfiguration");
        if (before)
            xmlAddPrevSibling(before, nic);
        else
            xmlAddChild(service, nic);
    }

    xmlNodePtr ip = find_child(nic, "IPConfiguration");
    ip = ip ? ip : xmlNewChild(nic, nic->ns, (const xmlChar *)"IPConfiguration", NULL);
    xmlNodePtr node = find_child(ip, "Type");
    node = node ? node : xmlNewChild(ip, ip->ns, (const xmlChar *)"Type", NULL);
    set_text(doc, node, type);
}

/* Adds a setting where stock configs keep it: after the first of these that the service has. */
static void add_setting(xmlNodePtr service, const char *name, const char *after_1, const char *after_2)
{
    xmlNodePtr after = find_child(service, after_1);
    after = after ? after : find_child(service, after_2);
    xmlNodePtr setting = xmlNewNode(service->ns, (const xmlChar *)name);
    xmlNodeSetContent(setting, (const xmlChar *)"true");
    if (after)
        xmlAddNextSibling(after, setting);
    else
        xmlAddChild(service, setting);
}

/* The unfiltered IMSConfiguration is the one LTE uses, and it only asks for a P-CSCF. Without the IM CN
   Subsystem Signalling Flag, a network may treat the ims PDN as general data (TS 23.228 annex E) and
   give no P-CSCF. */
static void request_ims_signalling(xmlNodePtr ims)
{
    for (xmlNodePtr n = ims->children; n; n = n->next)
    {
        if (n->type != XML_ELEMENT_NODE || xmlStrcmp(n->name, (const xmlChar *)"IMSConfiguration") != 0)
            continue;
        if (!find_child(n, "NetworkServiceFilter") && !find_child(n, "RequestSignallingBearerViaPCO"))
            add_setting(n, "RequestSignallingBearerViaPCO", "RequestPCSCFViaPCO", "RequestPCSCFViaPCO");
    }
}

/* The data service refuses APN changes on a service marked AppModifiable false, as many stock configs do. */
static void make_internet_editable(xmlDocPtr doc, xmlNodePtr data)
{
    xmlNodePtr internet = find_named(data, "ServiceConfiguration", "internet");
    if (!internet)
        return;

    xmlNodePtr modifiable = find_child(internet, "AppModifiable");
    if (modifiable)
        set_text(doc, modifiable, "true");
    else
        add_setting(internet, "AppModifiable", "AppSelectable", "AlwaysOn");
}

/*
 * Most stock "ims" services are plain data bearers, so only one with an IMSConfiguration is kept. A
 * replacement keeps the carrier's own APN and the LTE attach role: a profile with no attach service
 * can strand the phone off LTE.
 */
static void ensure_ims_service(xmlDocPtr doc, xmlNodePtr data, xmlDocPtr templates)
{
    xmlNodePtr old = find_named(data, "ServiceConfiguration", "ims");
    xmlChar *old_apn = NULL;
    int had_attach = 0;

    if (old)
    {
        if (find_child(old, "IMSConfiguration"))
            return;

        xmlNodePtr rat = find_child(old, "RadioAccessTechnology");
        xmlNodePtr apn = rat ? find_child(rat, "APN") : NULL;
        old_apn = apn ? xmlNodeGetContent(apn) : NULL;
        had_attach = find_child(old, "LTEAttachService") != NULL;
        xmlUnlinkNode(old);
        xmlFreeNode(old);
    }

    add_service(doc, data, templates, "ims");

    if (old_apn && old_apn[0] != '\0')
    {
        xmlNodePtr service = find_named(data, "ServiceConfiguration", "ims");
        xmlNodePtr rat = service ? find_child(service, "RadioAccessTechnology") : NULL;
        xmlNodePtr apn = rat ? find_child(rat, "APN") : NULL;
        if (apn)
            set_text(doc, apn, (const char *)old_apn);
    }
    xmlFree(old_apn);

    xmlNodePtr internet = find_named(data, "ServiceConfiguration", "internet");
    if (had_attach && internet && !find_child(internet, "LTEAttachService"))
        add_setting(internet, "LTEAttachService", "AlwaysOn", "Description");
}

static int has_blank_apn(xmlNodePtr service)
{
    xmlNodePtr rat = find_child(service, "RadioAccessTechnology");
    xmlNodePtr apn = rat ? find_child(rat, "APN") : NULL;
    xmlChar *text = apn ? xmlNodeGetContent(apn) : NULL;
    int blank = !text || text[0] == '\0';
    xmlFree(text);
    return blank;
}

/*
 * A stock attach service with no APN lets the network choose, and it may choose ims. The ims service
 * would then share a bearer opened without a P-CSCF request, so IMS never registers. Attaching on
 * internet instead lost the service, so ims takes the attach role and asks for a P-CSCF. It keeps
 * lte_admin's terms (always on, not gated on the data switch), since dropping the attach bearer drops LTE.
 */
static void attach_on_ims(xmlDocPtr doc, xmlNodePtr data)
{
    xmlNodePtr admin = find_named(data, "ServiceConfiguration", "lte_admin");
    xmlNodePtr ims = find_named(data, "ServiceConfiguration", "ims");
    if (!admin || !ims || !find_child(admin, "LTEAttachService") || !has_blank_apn(admin))
        return;

    xmlNodePtr alias = xmlNewNode(data->ns, (const xmlChar *)"ServiceConfigurationAlias");
    set_text(doc, xmlNewChild(alias, data->ns, (const xmlChar *)"Name", NULL), "lte_admin");
    set_text(doc, xmlNewChild(alias, data->ns, (const xmlChar *)"Reference", NULL), "ims");
    xmlNodePtr first_alias = find_child(data, "ServiceConfigurationAlias");
    if (first_alias)
        xmlAddPrevSibling(first_alias, alias);
    else
        xmlAddChild(data, alias);

    xmlUnlinkNode(admin);
    xmlFreeNode(admin);

    remove_child(ims, "Connectivity");
    xmlNodePtr always_on = find_child(ims, "AlwaysOn");
    if (always_on)
        set_text(doc, always_on, "true");
    else
        add_setting(ims, "AlwaysOn", "Description", "Name");
    if (!find_child(ims, "LTEAttachService"))
        add_setting(ims, "LTEAttachService", "AlwaysOn", "Description");
}

static char *next_tsv_field(char *field, char *out, size_t size)
{
    if (!field)
    {
        out[0] = '\0';
        return NULL;
    }

    char *next = strchr(field, '\t');
    if (next)
        *next++ = '\0';
    snprintf(out, size, "%s", field);
    return next;
}

/*
 * A stock carrier has a line per network row, keyed id:mcc:mnc:gid. The SIM takes the row its carrier
 * lookup would match: its network, and the longest GID prefix of the SIM's. A plain id line is a
 * carrier taken from AOSP, or an older table without row keys, which still applies until regenerated.
 */
static int load_carrier_apns(const char *path, int carrier_id, const char *mcc, const char *mnc, const char *gid1,
                             carrier_apns_t *out)
{
    char line[1024], best[1024];
    int best_rank = -1;
    int sim_known = mcc && mnc && mcc[0] != '\0' && mnc[0] != '\0';
    FILE *f = fopen(path, "r");
    if (!f)
        return 0;

    gid1 = gid1 ? gid1 : "";
    while (fgets(line, sizeof(line), f))
    {
        int rank, id = 0, row_mcc = 0, row_mnc = 0, gid_at = 0;
        size_t key_len = strcspn(line, "\t\r\n");

        if (memchr(line, ':', key_len))
        {
            /* %d skips tabs, so a key cut short could read on into the next field. */
            sscanf(line, "%d:%d:%d:%n", &id, &row_mcc, &row_mnc, &gid_at);
            if (!sim_known || gid_at == 0 || (size_t)gid_at > key_len || id != carrier_id ||
                row_mcc != atoi(mcc) || row_mnc != atoi(mnc))
                continue;

            size_t gid_len = key_len - (size_t)gid_at;
            if (strncasecmp(gid1, line + gid_at, gid_len) != 0)
                continue;
            rank = 1 + (int)gid_len;
        }
        else if (atoi(line) == carrier_id)
        {
            rank = 0;
        }
        else
        {
            continue;
        }

        if (rank > best_rank)
        {
            best_rank = rank;
            memcpy(best, line, sizeof(best));
        }
    }
    fclose(f);
    if (best_rank < 0)
        return 0;

    best[strcspn(best, "\r\n")] = '\0';
    char *field = strchr(best, '\t');
    field = field ? field + 1 : NULL;
    field = next_tsv_field(field, out->name, sizeof(out->name));
    field = next_tsv_field(field, out->apn, sizeof(out->apn));
    field = next_tsv_field(field, out->user, sizeof(out->user));
    field = next_tsv_field(field, out->password, sizeof(out->password));
    field = next_tsv_field(field, out->mms_apn, sizeof(out->mms_apn));
    field = next_tsv_field(field, out->mms_user, sizeof(out->mms_user));
    field = next_tsv_field(field, out->mms_password, sizeof(out->mms_password));
    next_tsv_field(field, out->protocol, sizeof(out->protocol));
    return 1;
}

static void apply_carrier_apns(xmlDocPtr doc, xmlNodePtr data, xmlDocPtr templates, const carrier_apns_t *apns)
{
    xmlNodePtr name = find_child(data, "Name");
    if (name && apns->name[0] != '\0')
        set_text(doc, name, apns->name);

    /*
     * Android requests this APN dual-stack. Telekom DE's internet.v6.telekom rejects an IPv4-only
     * request (net down reason 0x60020 on every attempt, so the phone had no mobile data). The stock
     * type was written for the stock APN, so it is only suspect when a different APN name replaces
     * it; a kept or same-named stock APN keeps its type (EE and Telus work on stock IPv4).
     */
    xmlNodePtr internet = find_named(data, "ServiceConfiguration", "internet");
    if (apns->apn[0] != '\0' && set_listed_apn(doc, internet, apns->apn, apns->user, apns->password) == 2 &&
        strcasecmp(apns->protocol, "IPV4V6") == 0)
        set_ip_type(doc, internet, "IPv4v6");

    if (apns->mms_apn[0] != '\0')
    {
        if (!find_named(data, "ServiceConfiguration", "mms"))
            add_service(doc, data, templates, "mms");
        set_listed_apn(doc, find_named(data, "ServiceConfiguration", "mms"), apns->mms_apn, apns->mms_user, apns->mms_password);
    }
}

static int same_as_file(const char *path, const xmlChar *mem, int len)
{
    int same = 0;
    FILE *f = fopen(path, "rb");
    if (!f)
        return 0;

    char *old = malloc((size_t)len + 1);
    if (old)
    {
        /* Reading one byte extra tells a longer file apart from an identical start. */
        same = fread(old, 1, (size_t)len + 1, f) == (size_t)len && memcmp(old, mem, (size_t)len) == 0;
        free(old);
    }
    fclose(f);
    return same;
}

static int save_profile(xmlDocPtr doc, const char *path)
{
    xmlChar *mem = NULL;
    int len = 0;
    int status = -1;
    char tmp[600];

    xmlDocDumpFormatMemoryEnc(doc, &mem, &len, "UTF-8", 1);
    if (!mem)
        return -1;

    if (same_as_file(path, mem, len))
    {
        xmlFree(mem);
        return 0;
    }

    snprintf(tmp, sizeof(tmp), "%s.tmp", path);
    FILE *f = fopen(tmp, "wb");
    if (f)
    {
        size_t written = fwrite(mem, 1, (size_t)len, f);
        if (fclose(f) == 0 && written == (size_t)len && chmod(tmp, 0644) == 0 && rename(tmp, path) == 0)
            status = 0;
        else
            remove(tmp);
    }

    xmlFree(mem);
    return status;
}

/* Returns 1 when it changed the setting. An ims service with the attach role has no
   Connectivity, so nothing is gated. */
static int set_data_gate(xmlDocPtr doc, xmlNodePtr data, int without_data)
{
    const char *want = without_data ? "Allow" : "AllowIfDataServicesEnabledOrVoLTECallActive";
    xmlNodePtr ims = find_named(data, "ServiceConfiguration", "ims");
    xmlNodePtr conn = ims ? find_child(ims, "Connectivity") : NULL;
    xmlNodePtr not_roaming = conn ? find_child(conn, "NotRoaming") : NULL;
    xmlChar *now = not_roaming ? xmlNodeGetContent(not_roaming) : NULL;
    int changed = now && xmlStrcmp(now, (const xmlChar *)want) != 0;

    if (changed)
        set_text(doc, not_roaming, want);
    xmlFree(now);
    return changed;
}

int carrier_profile_build(int carrier_id, const char *mcc, const char *mnc, const char *gid1, const char *config_dir,
                          const char *apns_path, const char *out_path, const char *ims_ip_type, int ims_signalling,
                          int without_data)
{
    char source[600];
    carrier_apns_t apns;
    memset(&apns, 0, sizeof(apns));
    int has_apns = load_carrier_apns(apns_path, carrier_id, mcc, mnc, gid1, &apns);

    /* Once linked, <id>.xml is this profile, and rebuilding from it changes nothing. */
    snprintf(source, sizeof(source), "%s/%d.xml", config_dir, carrier_id);
    if (access(source, R_OK) != 0)
        snprintf(source, sizeof(source), "%s/0.xml", config_dir);

    xmlInitParser();

    int status = -1;
    xmlDocPtr doc = xmlReadFile(source, NULL, XML_PARSE_NONET | XML_PARSE_NOBLANKS);
    xmlDocPtr templates = xmlReadMemory(k_service_templates, (int)sizeof(k_service_templates) - 1, "templates.xml",
                                        NULL, XML_PARSE_NONET | XML_PARSE_NOBLANKS);
    xmlNodePtr root = doc ? xmlDocGetRootElement(doc) : NULL;
    xmlNodePtr data = root ? find_child(root, "CarrierDataConfiguration") : NULL;

    if (data && templates)
    {
        if (has_apns)
            apply_carrier_apns(doc, data, templates, &apns);

        ensure_ims_service(doc, data, templates);
        attach_on_ims(doc, data);
        make_internet_editable(doc, data);

        /* Some carriers' ims APN reaches the IMS gateway only when requested IPv6-only; IPv4v6 gets a
           data bearer with no P-CSCF. */
        xmlNodePtr ims = ims_ip_type ? find_named(data, "ServiceConfiguration", "ims") : NULL;
        if (ims)
            set_ip_type(doc, ims, ims_ip_type);

        ims = ims_signalling ? find_named(data, "ServiceConfiguration", "ims") : NULL;
        if (ims)
            request_ims_signalling(ims);

        set_data_gate(doc, data, without_data);
        status = save_profile(doc, out_path);
    }

    if (templates)
        xmlFreeDoc(templates);
    if (doc)
        xmlFreeDoc(doc);
    return status;
}

/*
 * The ePDG block every profile gets while Wi-Fi calling is on; the gateways go in after gwPerimeter. The rest
 * is the hand-written Koodo block that carried the first Wi-Fi calls. cellular-control's profile parser takes
 * only cipher aes-128 or aes-256, hash and prf sha1 (anything else means sha256) and DH groups 1, 2, 5, 14
 * and 19-26. iked sends every entry as its own proposal in one IKE_SA_INIT (about 44 bytes each, no
 * fragmentation, so keep it to 16 or fewer); the key exchange uses the first entry's group, DH14, and iked
 * retries with the group a gateway asks for (INVALID_KE_PAYLOAD). The list covers about 94% of the ePDGs in
 * a public scan (vowifi.mobileatlas.eu, 2026-12-10); entry 4 is Telus/Koodo's.
 */
#define IKE(cipher, hash, prf, dh)                                                                                \
    "<ikeProposals><cipher>" cipher "</cipher><hash>" hash "</hash><prf>" prf "</prf><dhgroup>" dh "</dhgroup>" \
    "</ikeProposals>"
#define ESP(cipher, hash) "<ipsecProposals><cipher>" cipher "</cipher><hash>" hash "</hash></ipsecProposals>"

static const char k_epdg_template[] =
    "<EPDGConfiguration xmlns=\"" RIM_CARRIER_NS "\">"
    "<SupportedService>true</SupportedService>"
    "<IDR>aW1z</IDR>"
    /* WifiAndCellular sets the constraint that ePDG bring-up requires a connected cellular bearer. */
    "<AccessConfiguration>WifiOrCellular</AccessConfiguration>"
    "<AddressContinuity>true</AddressContinuity>"
    "<DisableCellularWhenConnected>true</DisableCellularWhenConnected>"
    "<VPNConfiguration>"
    "<pfsFlag>false</pfsFlag>"
    "<routingDomain>epdg</routingDomain>"
    "<gwAuth>pki</gwAuth>"
    "<gwLabel>rim_trusted</gwLabel>"
    "<gwPerimeter>global</gwPerimeter>"
    "<gwReqIdType>fqdn</gwReqIdType>"
    "<localAuth>eap_aka</localAuth>"
    "<localIdType>rfc822</localIdType>"
    "<epdgType>verizon-cisco</epdgType>"
    IKE("aes-256", "sha256", "sha256", "14")
    IKE("aes-128", "sha256", "sha256", "14")
    IKE("aes-128", "sha1", "sha1", "14")
    IKE("aes-128", "sha1", "sha256", "14")
    IKE("aes-256", "sha256", "sha1", "14")
    IKE("aes-256", "sha1", "sha1", "14")
    IKE("aes-128", "sha1", "sha1", "2")
    IKE("aes-256", "sha256", "sha256", "2")
    IKE("aes-256", "sha1", "sha1", "2")
    IKE("aes-128", "sha256", "sha256", "2")
    IKE("aes-256", "sha256", "sha256", "5")
    IKE("aes-256", "sha256", "sha1", "5")
    ESP("aes-256", "sha256")
    ESP("aes-128", "sha256")
    ESP("aes-256", "sha1")
    ESP("aes-128", "sha1")
    "</VPNConfiguration>"
    "</EPDGConfiguration>";

#undef IKE
#undef ESP

struct epdg_edit
{
    int on;
    int pfs;
    const char *const *ips;
    int n_ips;
};

/* The generic block with these gateways, in the profile's namespace. NULL on error. */
static xmlNodePtr new_epdg_block(xmlDocPtr doc, xmlNsPtr ns, const struct epdg_edit *e)
{
    xmlDocPtr tmpl = xmlReadMemory(k_epdg_template, (int)sizeof(k_epdg_template) - 1, "epdg.xml", NULL,
                                   XML_PARSE_NONET | XML_PARSE_NOBLANKS);
    xmlNodePtr root = tmpl ? xmlDocGetRootElement(tmpl) : NULL;
    xmlNodePtr block = root ? xmlDocCopyNode(root, doc, 1) : NULL;
    if (tmpl)
        xmlFreeDoc(tmpl);
    if (!block)
        return NULL;

    /* Profiles the data service reads declare one namespace: the copy takes the profile's. */
    xmlFreeNsList(block->nsDef);
    block->nsDef = NULL;
    block->ns = ns;
    use_namespace(block->children, ns);

    xmlNodePtr vpn = find_child(block, "VPNConfiguration");
    xmlNodePtr after = vpn ? find_child(vpn, "gwPerimeter") : NULL;
    for (int i = 0; after && i < e->n_ips; i++)
    {
        xmlNodePtr ip = xmlNewDocNode(doc, ns, (const xmlChar *)"gwIp", NULL);
        set_text(doc, ip, e->ips[i]);
        after = xmlAddNextSibling(after, ip);
    }
    if (!after)
    {
        xmlFreeNode(block);
        return NULL;
    }

    /* PFS: the IPsec rekey (CREATE_CHILD_SA) carries a DH14 key exchange. iked refuses PFS unless every ESP
       proposal names a group. ipseclt 7200 is the ESP lifetime on Telus's own modem profiles (iked rekeys at 90%,
       so every 108 minutes); without it the adapter uses 10800 s. */
    if (e->pfs)
    {
        set_text(doc, find_child(vpn, "pfsFlag"), "true");
        for (xmlNodePtr n = vpn->children; n; n = n->next)
            if (n->type == XML_ELEMENT_NODE && xmlStrcmp(n->name, (const xmlChar *)"ipsecProposals") == 0)
                set_text(doc, xmlNewChild(n, ns, (const xmlChar *)"dhgroup", NULL), "14");
        xmlNodePtr lt = xmlNewDocNode(doc, ns, (const xmlChar *)"ipseclt", NULL);
        set_text(doc, lt, "7200");
        xmlAddNextSibling(find_child(vpn, "epdgType"), lt);
    }
    return block;
}

static int same_node(xmlDocPtr doc, xmlNodePtr a, xmlNodePtr b)
{
    xmlBufferPtr buf_a = xmlBufferCreate(), buf_b = xmlBufferCreate();
    int same = buf_a && buf_b && xmlNodeDump(buf_a, doc, a, 0, 0) >= 0 && xmlNodeDump(buf_b, doc, b, 0, 0) >= 0 &&
               xmlStrcmp(xmlBufferContent(buf_a), xmlBufferContent(buf_b)) == 0;
    if (buf_a)
        xmlBufferFree(buf_a);
    if (buf_b)
        xmlBufferFree(buf_b);
    return same;
}

/*
 * On with gateways: the ims service gets exactly one ePDG block, the generic one with these gateways, in place
 * of any it had. Otherwise only an existing block's SupportedService is set to false: with false,
 * cellular-control drops the whole block, and the ims service stays a plain LTE PDN instead of going through
 * an interworking alias that nothing repairs while Wi-Fi calling is off. Returns 1 on a change, 0 without
 * one, -1 on error.
 */
static int set_epdg(xmlDocPtr doc, xmlNodePtr data, const void *arg)
{
    const struct epdg_edit *e = arg;
    xmlNodePtr ims = find_named(data, "ServiceConfiguration", "ims");
    xmlNodePtr old = ims ? find_child(ims, "EPDGConfiguration") : NULL;
    if (!ims)
        return 0;

    if (!e->on || e->n_ips <= 0)
    {
        xmlNodePtr supported = old ? find_child(old, "SupportedService") : NULL;
        xmlChar *now = supported ? xmlNodeGetContent(supported) : NULL;
        int changed = now && xmlStrcmp(now, (const xmlChar *)"false") != 0;

        if (changed)
            set_text(doc, supported, "false");
        xmlFree(now);
        return changed;
    }

    xmlNodePtr block = new_epdg_block(doc, ims->ns, e);
    if (!block)
        return -1;

    int changed = !old || !same_node(doc, old, block);
    /* A second block would be a second gateway set; only the first one is kept, now the generic one. */
    for (xmlNodePtr extra = old ? old->next : NULL, next; extra; extra = next)
    {
        next = extra->next;
        if (extra->type == XML_ELEMENT_NODE && xmlStrcmp(extra->name, (const xmlChar *)"EPDGConfiguration") == 0)
        {
            xmlUnlinkNode(extra);
            xmlFreeNode(extra);
            changed = 1;
        }
    }

    if (!changed)
    {
        xmlFreeNode(block);
        return 0;
    }
    if (old)
    {
        xmlReplaceNode(old, block);
        xmlFreeNode(old);
    }
    else
    {
        xmlAddChild(ims, block);
    }
    return 1;
}

static int edit_profile(const char *path, int (*edit)(xmlDocPtr, xmlNodePtr, const void *), const void *arg)
{
    int status = -1;

    xmlInitParser();
    xmlDocPtr doc = xmlReadFile(path, NULL, XML_PARSE_NONET | XML_PARSE_NOBLANKS);
    xmlNodePtr root = doc ? xmlDocGetRootElement(doc) : NULL;
    xmlNodePtr data = root ? find_child(root, "CarrierDataConfiguration") : NULL;

    /* Only a real change is saved, so a hand profile keeps its layout and timestamp. */
    if (data)
    {
        int changed = edit(doc, data, arg);
        status = changed < 0 ? -1 : changed ? (save_profile(doc, path) == 0 ? 1 : -1) : 0;
    }

    if (doc)
        xmlFreeDoc(doc);
    return status;
}

static int edit_data_gate(xmlDocPtr doc, xmlNodePtr data, const void *arg)
{
    return set_data_gate(doc, data, *(const int *)arg);
}

int carrier_profile_set_data_gate(const char *path, int without_data)
{
    return edit_profile(path, edit_data_gate, &without_data);
}

int carrier_profile_set_epdg(const char *path, int on, int pfs, const char *const ips[], int n_ips)
{
    struct epdg_edit e = {on, pfs, ips, n_ips};
    return edit_profile(path, set_epdg, &e);
}
