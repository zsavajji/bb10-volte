/* Run with `make test`. Builds radio_state.c and daemon_ready.c against a fake SIM status file. */
#include <assert.h>
#include <stdarg.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>

/* The real header needs QNX's slog2. */
#define PLATFORM_LOG_H
#define LOG_VERBOSE(...) ((void)0)
void log_msg(const char *fmt, ...);
void bbe_exit_fail(const char *err_msg, int code);

#include "platform_pps.c"
#include "sim_identity.c"
#include "radio_state.c"
#include "daemon_ready.c"
#include "switches.c"

static const char *g_status = "";
char g_data_path[512] = "/nonexistent";
int g_wifi_calling;
static int g_logged;

void log_msg(const char *fmt, ...)
{
    (void)fmt;
    g_logged++;
}

void bbe_exit_fail(const char *err_msg, int code)
{
    (void)err_msg, (void)code;
}

void daemon_monitor_exit_if_stopped(void)
{
}

/* switches.c links write_file(); only switch_set() calls it. */
int write_file(const char *path, const char *content, mode_t mode)
{
    (void)path, (void)content, (void)mode;
    return -1;
}

void app_requests_init(void) {}
void app_requests_poll_busy(void) {}
volatile sig_atomic_t g_restart_requested;
int daemon_monitor_run_until_stopped(int with_berry)
{
    (void)with_berry;
    return 0;
}

void carrier_publish_fix_before_lte(void)
{
}

bool wifi_calling_decide(bool lookup)
{
    (void)lookup;
    return false;
}
bool wifi_calling_paused(void) { return false; }
int ims_status_registered(void) { return 0; }
void ims_service_stop(void) {}
int find_pid_by_name(const char *name, int strict)
{
    (void)name, (void)strict;
    return 0;
}

static const char *g_slog_last = "";

int run_cmd_capture(const char *cmd, char *out, size_t max_len)
{
    (void)cmd;
    snprintf(out, max_len, "%s", g_slog_last);
    return (int)strlen(out);
}

int read_file(const char *path, char *buf, size_t max_len)
{
    (void)path;
    snprintf(buf, max_len, "%s", g_status);
    return (int)strlen(buf);
}

/* One "name:encoding:value" line per call, like the real parser's attributes. */
int ppsparse(char **pbuf, const char *objnames[], const char *attrnames[], pps_attrib_t *info, int flags)
{
    (void)objnames, (void)attrnames, (void)flags;
    char *line = *pbuf;
    if (!*line)
        return PPS_END;

    char *end = strchr(line, '\n');
    if (end)
        *end++ = '\0';
    *pbuf = end ? end : line + strlen(line);

    char *enc = strchr(line, ':');
    *enc++ = '\0';
    info->attr_name = line;
    info->value = strchr(enc, ':') + 1;
    return PPS_ATTRIBUTE;
}

int main(void)
{
    char mcc[4], mnc[4], gid1[41];

    const char *sim = "gid1::eeff\nhplmn:json:{\"mcc\":\"234\",\"mnc\":\"30\"}\nuicc_state:json:{\"state\":\"READY\"}\n";
    assert(sim_identity_parse(sim, mcc, sizeof(mcc), mnc, sizeof(mnc), gid1, sizeof(gid1)) == 1);
    assert(strcmp(mcc, "234") == 0 && strcmp(mnc, "30") == 0 && strcmp(gid1, "eeff") == 0);

    /* No GID1: the carrier matches on the network alone. */
    const char *no_gid1 = "imsi_hplmn:json:{\"mcc\":\"310\",\"mnc\":\"260\"}\n";
    assert(sim_identity_parse(no_gid1, mcc, sizeof(mcc), mnc, sizeof(mnc), gid1, sizeof(gid1)) == 1);
    assert(strcmp(mcc, "310") == 0 && strcmp(mnc, "260") == 0 && gid1[0] == '\0');

    assert(sim_identity_parse("gid1::eeff\n", mcc, sizeof(mcc), mnc, sizeof(mnc), gid1, sizeof(gid1)) == 0);

    /* The daemon started on this SIM; sim_identity_changed() compares against it. */
    g_status = sim;
    assert(sim_identity_detect() == 1);
    assert(!sim_identity_changed() && g_logged == 0);

    g_status = "gid1::eeff\nhplmn:json:{\"mcc\":\"234\",\"mnc\":\"15\"}\nuicc_state:json:{\"state\":\"READY\"}\n";
    assert(sim_identity_changed() && g_logged == 1);

    g_status = "gid1::aa00\nhplmn:json:{\"mcc\":\"234\",\"mnc\":\"30\"}\nuicc_state:json:{\"state\":\"READY\"}\n";
    assert(sim_identity_changed());

    /* A SIM that is still starting up reports nothing usable yet. */
    g_status = "hplmn:json:{\"mcc\":\"234\",\"mnc\":\"15\"}\nuicc_state:json:{\"state\":\"PIN_REQUIRED\"}\n";
    assert(!sim_identity_changed());
    g_status = "uicc_state:json:{\"state\":\"READY\"}\n";
    assert(!sim_identity_changed());
    g_status = "gid1::eeff\nhplmn:json:{\"mcc\":\"234\",\"mnc\":\"15\"}\nuicc_state:json:{\"state\":\"NOT_READY\"}\n";
    assert(!sim_identity_changed());

    /* The ICCID is only ever kept as a hash. */
    const char *a = "gid1::eeff\niccid::8949000000000000001\nimsi_hplmn:json:{\"mcc\":\"234\",\"mnc\":\"30\"}\n";
    const char *b = "gid1::eeff\niccid::8949000000000000002\nimsi_hplmn:json:{\"mcc\":\"234\",\"mnc\":\"30\"}\n";
    assert(sim_identity_hash(a) != 0 && sim_identity_hash(a) == sim_identity_hash(a));
    assert(sim_identity_hash(a) != sim_identity_hash(b));
    assert(sim_identity_hash("iccid:str:8949000000000000001\r\n") == sim_identity_hash(a));
    assert(sim_identity_hash("gid1::eeff\n") == 0);
    assert(sim_identity_hash("iccid::\ngid1::eeff\n") == 0);
    assert(sim_identity_hash("xiccid::8949000000000000001\n") == 0);

    /* Same MCC/MNC/GID1, another SIM: the restart path runs again. */
    const char *ready = "uicc_state:json:{\"state\":\"READY\"}\n";
    char status_a[512], status_b[512];
    snprintf(status_a, sizeof(status_a), "%s%s", a, ready);
    snprintf(status_b, sizeof(status_b), "%s%s", b, ready);
    g_status = status_a;
    assert(sim_identity_detect() == 1 && g_sim.id == sim_identity_hash(a));
    g_logged = 0;
    assert(!sim_identity_changed() && g_logged == 0);
    g_status = status_b;
    assert(sim_identity_changed() && g_logged == 1);

    /* No ICCID on either side: nothing to compare. */
    g_status = sim;
    assert(!sim_identity_changed());

    /* carrier_mgr's newest marker, as in a tester's bundle: running from 14:30:14 until 14:31:59. */
    g_slog_last = "Nov 13 14:28:21.485  carrier_mgr.6910044  low_rate_log  0  Finished uninstall/preseed bars function\n";
    assert(!carrier_mgr_busy());
    g_slog_last = "Nov 13 14:30:14.913  carrier_mgr.6910044  low_rate_log  0  Start checking if we need to uninstall/preseed bars\n";
    assert(carrier_mgr_busy());
    g_slog_last = "Nov 13 14:31:59.843  carrier_mgr.6910044  low_rate_log  0  Finished uninstall/preseed bars function\n";
    assert(!carrier_mgr_busy());
    /* No carrier_mgr buffer, or slog2info missing: don't wait. */
    g_slog_last = "";
    assert(!carrier_mgr_busy());

    printf("test_sim_carrier: OK\n");
    return 0;
}
