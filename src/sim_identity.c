#include "sim_identity.h"
#include "platform_pps.h"
#include "platform_file.h"
#include "platform_log.h"

#include <stdio.h>
#include <string.h>

sim_identity_t g_sim = {{0}, {0}, {0}, 0};

static int parse_json_key_value(const char *src, const char *key, char *out_val, size_t max_len)
{
    char search_pattern[32];
    snprintf(search_pattern, sizeof(search_pattern), "\"%s\":\"", key);

    const char *pos = strstr(src, search_pattern);
    if (!pos)
        return 0;

    pos += strlen(search_pattern);
    size_t i = 0;
    while (pos[i] >= '0' && pos[i] <= '9' && i < (max_len - 1))
    {
        out_val[i] = pos[i];
        i++;
    }
    out_val[i] = '\0';
    return i > 0;
}

int sim_identity_parse(const char *buf, char *mcc, size_t mcc_len, char *mnc, size_t mnc_len, char *gid1, size_t gid1_len)
{
    /* A SIM may have no GID1, and carriers then match on the network alone. */
    const char *gid1_pos = strstr(buf, "gid1::");
    gid1[0] = '\0';
    if (gid1_pos)
    {
        size_t len = strspn(gid1_pos + 6, "0123456789abcdefABCDEF");
        if (len < gid1_len)
        {
            memcpy(gid1, gid1_pos + 6, len);
            gid1[len] = '\0';
        }
    }

    const char *hplmn_pos = strstr(buf, "imsi_hplmn");
    if (!hplmn_pos)
        hplmn_pos = strstr(buf, "hplmn");

    if (hplmn_pos)
    {
        if (parse_json_key_value(hplmn_pos, "mcc", mcc, mcc_len) &&
            parse_json_key_value(hplmn_pos, "mnc", mnc, mnc_len))
        {
            return 1;
        }
    }
    return 0;
}

/* Hash of the ICCID attribute, 0 when there is none. The ICCID is personal data: only the
   hash leaves this function. */
unsigned long sim_identity_hash(const char *buf)
{
    const char *p = buf;
    unsigned long h = 5381;

    while (p && strncmp(p, "iccid:", 6) != 0)
    {
        p = strchr(p, '\n');
        if (p)
            p++;
    }
    if (!p)
        return 0;

    /* name:type:value, the type may be empty */
    p += 6 + strcspn(p + 6, ":\n");
    if (*p++ != ':' || *p == '\0' || *p == '\n' || *p == '\r')
        return 0;

    for (; *p && *p != '\n' && *p != '\r'; p++)
        h = h * 33 + (unsigned char)*p;
    h &= 0xffffffffUL;
    return h ? h : 1;
}

int sim_identity_detect(void)
{
    char buf[8192]; /* Holds about 20 attributes, so iccid is not cut off. */
    if (read_file(PPS_UICC_PATH, buf, sizeof(buf)) < 0)
        return 0;

    /* A failed parse leaves g_sim as it was. */
    char mcc[sizeof(g_sim.mcc)], mnc[sizeof(g_sim.mnc)], gid1[sizeof(g_sim.gid1)];
    if (!sim_identity_parse(buf, mcc, sizeof(mcc), mnc, sizeof(mnc), gid1, sizeof(gid1)))
        return 0;

    memcpy(g_sim.mcc, mcc, sizeof(mcc));
    memcpy(g_sim.mnc, mnc, sizeof(mnc));
    memcpy(g_sim.gid1, gid1, sizeof(gid1));
    g_sim.id = sim_identity_hash(buf);
    return 1;
}

/* Polled by the monitor: a SIM from another carrier needs the startup path again. */
int sim_identity_changed(void)
{
    char buf[8192];
    char mcc[sizeof(g_sim.mcc)], mnc[sizeof(g_sim.mnc)], gid1[sizeof(g_sim.gid1)];

    if (read_file(PPS_UICC_PATH, buf, sizeof(buf)) < 0 ||
        !pps_attr_contains(PPS_UICC_PATH, "uicc_state", UICC_READY) ||
        !sim_identity_parse(buf, mcc, sizeof(mcc), mnc, sizeof(mnc), gid1, sizeof(gid1)))
        return 0;

    if (strcmp(mcc, g_sim.mcc) == 0 && strcmp(mnc, g_sim.mnc) == 0 && strcmp(gid1, g_sim.gid1) == 0)
    {
        /* Same carrier, but another contract may allow what the previous SIM was refused. */
        unsigned long id = sim_identity_hash(buf);

        if (id && g_sim.id && id != g_sim.id)
        {
            log_msg("[BBE] SIM_CHANGED: new SIM, same carrier");
            return 1;
        }
        return 0;
    }

    log_msg("[BBE] SIM_CHANGED: mcc=%s mnc=%s (was %s %s)", mcc, mnc, g_sim.mcc, g_sim.mnc);
    return 1;
}
