/* Host tests for the settings app's log parsers and the zip writer. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "app_parse.h"
#include "dial_sip_log.h"
#include "dial_format.h"
#include "platform_zip.h"
#include "platform_file.h"

static void test_request(void)
{
    char mode[16], request[32], knob[32], action[16];
    int refresh = 0, debug = 0;

    assert(app_parse_request("mode=sip-learned\nrefresh=1\nrequest=42\n",
                                        mode, sizeof(mode), request, sizeof(request),
                                        &refresh, &debug, knob, sizeof(knob), action, sizeof(action)) == 1);
    assert(strcmp(mode, "sip-learned") == 0);
    assert(strcmp(request, "42") == 0);
    assert(refresh == 1 && debug == 0);

    assert(app_parse_request("debug=1\nrequest=7\n", mode, sizeof(mode),
                                        request, sizeof(request), &refresh, &debug, knob, sizeof(knob), action, sizeof(action)) == 1);
    assert(strcmp(mode, "") == 0);
    assert(strcmp(request, "7") == 0);
    assert(debug == 1 && refresh == 0);

    assert(app_parse_request("knob=rtcp-bw:1\nrequest=5\n", mode, sizeof(mode),
                                        request, sizeof(request), &refresh, &debug, knob,
                                        sizeof(knob), action, sizeof(action)) == 1);
    assert(strcmp(knob, "rtcp-bw:1") == 0);
    assert(strcmp(mode, "") == 0);

    /* The DNS knob carries its setting; the daemon's knob buffer is 96 bytes. */
    {
        char dns[96];
        const char *longest = "dns:manual,255.255.255.254,255.255.255.253";
        char text[160];

        assert(app_parse_request("knob=dns:manual,1.1.1.1,9.9.9.9\nrequest=6\n", mode,
                                            sizeof(mode), request, sizeof(request), &refresh,
                                            &debug, dns, sizeof(dns), action, sizeof(action)) == 1);
        assert(strcmp(dns, "dns:manual,1.1.1.1,9.9.9.9") == 0);
        snprintf(text, sizeof(text), "knob=%s\nrequest=6\n", longest);
        assert(app_parse_request(text, mode, sizeof(mode), request, sizeof(request),
                                            &refresh, &debug, dns, sizeof(dns), action,
                                            sizeof(action)) == 1);
        assert(strcmp(dns, longest) == 0);
    }

    assert(app_parse_request("action=fetch\nrequest=9\n", mode, sizeof(mode), request,
                                        sizeof(request), &refresh, &debug, knob, sizeof(knob),
                                        action, sizeof(action)) == 1);
    assert(strcmp(action, "fetch") == 0 && strcmp(mode, "") == 0 && strcmp(knob, "") == 0);
    assert(app_parse_request("action=restart\nrequest=10\n", mode, sizeof(mode), request,
                                        sizeof(request), &refresh, &debug, knob, sizeof(knob),
                                        action, sizeof(action)) == 1);
    assert(strcmp(action, "restart") == 0);

    /* No request stamp: not a new request. */
    assert(app_parse_request("mode=tel\n", mode, sizeof(mode), request,
                                        sizeof(request), &refresh, &debug, knob, sizeof(knob), action, sizeof(action)) == 0);
    assert(app_parse_request(NULL, mode, sizeof(mode), request, sizeof(request),
                                        &refresh, &debug, knob, sizeof(knob), action, sizeof(action)) == 0);
}

static void test_learned_domain(void)
{
    const char *slog =
        "Nov 10 17:23:17.416 ims_rrm sip INVITE sip:<hidden>@ims.mnc001.mcc262.3gppnetwork.org SIP/2.0\n"
        "Nov 10 17:23:17.416 ims_rrm sip P-Associated-URI: <sip:+491234@ims.telekom.de>, <tel:+491234>\n"
        "Nov 10 17:23:17.416 ims_rrm sip <uri>sip:+491234@ims.telekom.de</uri>\n"
        "Nov 10 17:23:17.416 ims_rrm sip From: <sip:+491234@ims.telekom.de>;tag=x\n";
    char out[128];

    assert(dial_sip_log_learned_domain(slog, out, sizeof(out)) == 1);
    assert(strcmp(out, "ims.telekom.de") == 0);

    /* Only an IMSI domain: used as the fallback, so the toggle works on carriers whose
       IMPU lives in ims.mnc...3gppnetwork.org. Anonymous is still skipped. */
    assert(dial_sip_log_learned_domain(
               "P-Associated-Uri: <sip:262011234567890@ims.mnc001.mcc262.3gppnetwork.org>\n"
               "P-Associated-Uri: <sip:anonymous@anonymous.invalid>\n",
               out, sizeof(out)) == 1);
    assert(strcmp(out, "ims.mnc001.mcc262.3gppnetwork.org") == 0);

    /* Spark NZ (a tester's bundles): reginfo contact IPs and a One NZ caller's From/To must not
       win over our own aor / P-Associated-Uri. */
    assert(dial_sip_log_learned_domain(
               "<uri>sip:+6421@10.212.31.53:5060;transport=tcp</uri>\n"
               "From: <sip:+6421=x@vodafone.co.nz;user=phone>;tag=a\n"
               "To: <sip:+6427@vodafone.co.nz>\n"
               "<registration aor=\"sip:5300512@ims.mnc005.mcc530.3gppnetwork.org\" id=\"1\">\n",
               out, sizeof(out)) == 1);
    assert(strcmp(out, "ims.mnc005.mcc530.3gppnetwork.org") == 0);
    /* CoopVoce: slog wrapped the reginfo body inside the aor's domain. Half a domain is not one. */
    assert(dial_sip_log_learned_domain(
               "P-Associated-URI: <sip:+3935@ims.mnc053.mcc222.3gppnetwork.org>\n"
               "<registration aor=\"sip:+3935@ims.mnc053.mcc222.3gppnetwork.\n"
               "org\" id=\"1\">\n",
               out, sizeof(out)) == 1);
    assert(strcmp(out, "ims.mnc053.mcc222.3gppnetwork.org") == 0);
    assert(dial_sip_log_learned_domain("aor=\"sip:+3935@ims.mnc053.mcc222.3gppnetwork.\n", out,
                                               sizeof(out)) == 0);
    assert(dial_sip_log_learned_domain("From: <sip:+6421@vodafone.co.nz>\n", out,
                                               sizeof(out)) == 0);
    assert(dial_sip_log_learned_domain("", out, sizeof(out)) == 0);
    assert(dial_sip_log_learned_domain(NULL, out, sizeof(out)) == 0);
}

static void test_last_call(void)
{
    const char *failed =
        "createOutDialog(): R-URI: sip:+491234@ims.telekom.de;user=phone\n"
        "SIP/2.0 100 Trying\n"
        "Reason: SIP;cause=503;text=\"Service Unavailable (1:223)\"\n"
        "onDialogStateChange() 0 => 4\n"
        "onDialogEnded(): call-id x, reason 5, code 503\n";
    const char *connected =
        "createOutDialog(): R-URI: tel:+391234\n"
        "onDialogStateChange() 0 => 0\n"
        "onDialogStateChange() 0 => 2\n"
        "onDialogStateChange() 2 => 4\n"
        "onDialogEnded(): call-id x, reason 3, code 16\n";
    dial_call_t call;

    dial_sip_log_last_call(failed, &call);
    assert(strcmp(call.result, "503 (1:223)") == 0);
    assert(strcmp(call.uri, "ims.telekom.de") == 0);
    assert(call.code == 503 && !call.connected && !call.in_progress);

    dial_sip_log_last_call(connected, &call);
    assert(strcmp(call.result, "connected") == 0);
    assert(strcmp(call.uri, "tel:") == 0);
    assert(call.connected && !call.in_progress);

    /* The reg-event SUBSCRIBE after a registration is not a call. */
    const char *subscribe_only =
        "sip.ua.client: SubscribeToRegInfo(): uri sip:+391234@ims.mnc053.mcc222.3gppnetwork.org\n"
        "sip.stack.dialogmanager: createOutDialog(): R-URI: sip:+391234@ims.mnc053.mcc222.3gppnetwork.org\n";
    dial_sip_log_last_call(subscribe_only, &call);
    assert(strcmp(call.result, "no call seen") == 0);
    assert(call.id == 0);

    char after[512];
    snprintf(after, sizeof(after), "%s%s", connected, subscribe_only);
    dial_sip_log_last_call(after, &call);
    assert(strcmp(call.result, "connected") == 0);
    assert(strcmp(call.uri, "tel:") == 0);

    dial_sip_log_last_call("", &call);
    assert(strcmp(call.result, "no call seen") == 0);
    assert(call.uri[0] == '\0');
    assert(call.id == 0);

    /* T-Mobile PL at one bar of LTE: the network found no voice bearer. Not about the address. */
    const char *no_bearer =
        "createOutDialog(): R-URI: tel:+48123\n"
        "SIP/2.0 503 Service Unavailable\n"
        "Reason: SIP;cause=503;text=\"PO: ASR: INSUFFICIENT_BEARER_RESOURCES\"\n"
        "onDialogEnded(): call-id x, reason 5, code 503\n";
    dial_sip_log_last_call(no_bearer, &call);
    assert(strcmp(call.result, "503 (no voice bearer)") == 0);
    assert(call.code == 503 && call.no_bearer && !dial_call_refused(&call));

    /* The same network's other wording. */
    dial_sip_log_last_call("createOutDialog(): R-URI: tel:+48123\n"
                           "SIP/2.0 503 Service Unavailable\n"
                           "Reason: SIP;cause=503;text=\"PO: RAR: INDICATION_OF_FAILED_RESOURCES_ALLOCATION\"\n"
                           "onDialogEnded(): call-id x, reason 5, code 503\n", &call);
    assert(strcmp(call.result, "503 (no voice bearer)") == 0);
    assert(call.no_bearer && !dial_call_refused(&call));

    /* Free Mobile France, 0.2 s after its 183. */
    dial_sip_log_last_call("createOutDialog(): R-URI: tel:+33123\n"
                           "SIP/2.0 503 Service Unavailable\n"
                           "Reason: SIP;cause=503;text=\"PO: ASR: BEARER_RELEASED\"\n"
                           "onDialogEnded(): call-id x, reason 5, code 503\n", &call);
    assert(strcmp(call.result, "503 (no voice bearer)") == 0);
    assert(call.no_bearer && !dial_call_refused(&call));

    char next[512];
    snprintf(next, sizeof(next), "%s%s", no_bearer, "createOutDialog(): R-URI: tel:+48123\n"
                                                   "onDialogEnded(): call-id y, reason 5, code 503\n");
    dial_sip_log_last_call(next, &call);
    assert(!call.no_bearer && dial_call_refused(&call));

    dial_sip_log_last_call("createOutDialog(): R-URI: tel:+10000000000\n", &call);
    assert(strcmp(call.result, "in progress") == 0);
    assert(call.in_progress);
}

static void test_call_id(void)
{
    const char *a = "10:00:01 createOutDialog(): R-URI: tel:+10000000000\n"
                    "onDialogEnded(): call-id x, reason 5, code 503\n";
    const char *b = "10:05:09 createOutDialog(): R-URI: tel:+10000000000\n"
                    "onDialogEnded(): call-id x, reason 5, code 503\n";
    dial_call_t c1, c2;

    dial_sip_log_last_call(a, &c1);
    dial_sip_log_last_call(a, &c2);
    assert(c1.id != 0);
    assert(c1.id == c2.id);

    dial_sip_log_last_call(b, &c2);
    assert(c2.id != 0 && c2.id != c1.id);
}

static void test_auto(void)
{
    dial_call_t c;
    const char *imsi = "ims.mnc001.mcc262.3gppnetwork.org";

    dial_format_t f;

    assert(dial_format_letter(DIAL_TEL) == 't');
    assert(dial_format_letter(DIAL_SIP_IMSI) == 'i');
    assert(dial_format_letter(DIAL_SIP_LEARNED) == 'l');
    assert(dial_format_from_letter('l', &f) && f == DIAL_SIP_LEARNED);
    assert(dial_format_from_letter('t', &f) && f == DIAL_TEL);
    assert(!dial_format_from_letter('x', &f));

    assert(dial_format_auto_next("", false, &f) && f == DIAL_TEL);
    assert(dial_format_auto_next("t", true, &f) && f == DIAL_SIP_LEARNED);
    assert(dial_format_auto_next("t", false, &f) && f == DIAL_SIP_IMSI);
    assert(dial_format_auto_next("tl", true, &f) && f == DIAL_SIP_IMSI);
    assert(!dial_format_auto_next("tli", true, &f));
    assert(!dial_format_auto_next("ti", false, &f));

    memset(&c, 0, sizeof(c));
    c.code = 503;
    assert(dial_call_refused(&c) == 1);
    c.code = 404;
    assert(dial_call_refused(&c) == 0);
    c.code = 484;
    assert(dial_call_refused(&c) == 0);
    c.code = 403;
    assert(dial_call_refused(&c) == 0);
    c.code = 486;
    assert(dial_call_refused(&c) == 0);
    c.code = 487;
    assert(dial_call_refused(&c) == 0);
    c.code = 580;
    assert(dial_call_refused(&c) == 0);
    c.code = 503;
    c.connected = 1;
    assert(dial_call_refused(&c) == 0);
    c.connected = 0;
    c.code = 0;
    assert(dial_call_refused(&c) == 0);

    memset(&c, 0, sizeof(c));
    assert(!dial_call_format(&c, imsi, &f));
    snprintf(c.uri, sizeof(c.uri), "tel:");
    assert(dial_call_format(&c, imsi, &f) && f == DIAL_TEL);
    snprintf(c.uri, sizeof(c.uri), "%s", imsi);
    assert(dial_call_format(&c, imsi, &f) && f == DIAL_SIP_IMSI);
    snprintf(c.uri, sizeof(c.uri), "ims.example.net");
    assert(dial_call_format(&c, imsi, &f) && f == DIAL_SIP_LEARNED);
}

static void test_apn(void)
{
    const char *xml =
        "<CarrierConfiguration>\n"
        "<ServiceConfiguration><Name>ims_admin</Name><RadioAccessTechnology><APN>admin.apn</APN>"
        "</RadioAccessTechnology></ServiceConfiguration>\n"
        "<ServiceConfiguration><Name>internet</Name><NetworkInterfaceConfiguration><Type>IPv4v6</Type>"
        "</NetworkInterfaceConfiguration><RadioAccessTechnology><APN>internet.v6.telekom</APN>"
        "</RadioAccessTechnology></ServiceConfiguration>\n"
        "<ServiceConfiguration><Name>ims</Name><NetworkInterfaceConfiguration><Type>IPv6</Type>"
        "</NetworkInterfaceConfiguration><RadioAccessTechnology><APN>ims</APN></RadioAccessTechnology>"
        "<Enabled>true</Enabled></ServiceConfiguration>\n"
        "<ServiceConfiguration><Name>wap</Name><RadioAccessTechnology><APN></APN></RadioAccessTechnology>"
        "</ServiceConfiguration>\n"
        "<ServiceConfiguration><Name>mms</Name><RadioAccessTechnology><APN/></RadioAccessTechnology>"
        "</ServiceConfiguration>\n"
        "<ServiceConfiguration><Name>tether</Name><RadioAccessTechnology><APN>\n  tether.apn \t</APN>"
        "</RadioAccessTechnology></ServiceConfiguration>\n"
        "</CarrierConfiguration>\n";
    char out[64];

    assert(app_parse_apn(xml, "internet", out, sizeof(out)) == 1);
    assert(strcmp(out, "internet.v6.telekom") == 0);
    /* ims_admin comes first: only the exact name counts. */
    assert(app_parse_apn(xml, "ims", out, sizeof(out)) == 1);
    assert(strcmp(out, "ims") == 0);
    assert(app_parse_apn(xml, "tether", out, sizeof(out)) == 1);
    assert(strcmp(out, "tether.apn") == 0);

    /* mms has <APN/>; the next service's (tether's) APN must not leak into it. */
    assert(app_parse_apn(xml, "mms", out, sizeof(out)) == 0 && out[0] == '\0');
    assert(app_parse_apn(xml, "wap", out, sizeof(out)) == 0 && out[0] == '\0');
    snprintf(out, sizeof(out), "stale");
    assert(app_parse_apn(xml, "dun", out, sizeof(out)) == 0 && out[0] == '\0');
    assert(app_parse_apn(xml, "internet", out, 8) == 0 && out[0] == '\0');
    assert(app_parse_apn(NULL, "ims", out, sizeof(out)) == 0 && out[0] == '\0');
}

static void test_zip(void)
{
    char dir[] = "/tmp/volte-zip-XXXXXX";
    char zip[] = "/tmp/volte-zip-test.zip";
    unsigned char buf[4096];
    FILE *f;
    size_t n;

    assert(mkdtemp(dir) != NULL);
    char path[512];
    snprintf(path, sizeof(path), "%s/a.txt", dir);
    f = fopen(path, "w");
    assert(f && fputs("hello", f) >= 0);
    fclose(f);
    snprintf(path, sizeof(path), "%s/b.txt", dir);
    f = fopen(path, "w");
    assert(f && fputs("world", f) >= 0);
    fclose(f);

    /* A link planted under the temp name (another app in the shared folder) is replaced, never
       written through. */
    {
        char tmpname[64];
        snprintf(tmpname, sizeof(tmpname), "%s.tmp", zip);
        unlink(tmpname);
        f = fopen("/tmp/volte-zip-victim", "w");
        assert(f && fputs("keep", f) >= 0);
        fclose(f);
        assert(symlink("/tmp/volte-zip-victim", tmpname) == 0);
    }
    unlink(zip);
    assert(zip_directory(dir, zip) == 0);
    f = fopen("/tmp/volte-zip-victim", "r");
    assert(f && fread(buf, 1, sizeof(buf), f) == 4 && memcmp(buf, "keep", 4) == 0);
    fclose(f);
    unlink("/tmp/volte-zip-victim");

    f = fopen(zip, "rb");
    assert(f);
    n = fread(buf, 1, sizeof(buf), f);
    fclose(f);
    assert(n > 22);
    assert(memcmp(buf, "PK\x03\x04", 4) == 0);

    /* End of central directory: count = 2. */
    for (size_t i = n; i >= 22; i--)
    {
        if (memcmp(buf + i - 22, "PK\x05\x06", 4) == 0)
        {
            assert(buf[i - 22 + 10] == 2 && buf[i - 22 + 11] == 0);
            break;
        }
        if (i == 22)
            assert(0);
    }

    /* Compressible files are deflated: unzip has to give them back. */
    snprintf(path, sizeof(path), "%s/log.txt", dir);
    f = fopen(path, "w");
    assert(f);
    for (int i = 0; i < 20000; i++)
        fprintf(f, "line %d of a log\n", i % 97);
    long size = ftell(f);
    fclose(f);
    assert(zip_directory(dir, zip) == 0);
    f = fopen(zip, "rb");
    assert(f && fseek(f, 0, SEEK_END) == 0 && ftell(f) < size / 10);
    fclose(f);
    char cmd[1024];
    snprintf(cmd, sizeof(cmd), "unzip -tq %s >/dev/null && unzip -p %s log.txt | cmp -s - %s", zip, zip, path);
    assert(system(cmd) == 0);
    unlink(path);

    unlink(zip);
    snprintf(path, sizeof(path), "%s/a.txt", dir);
    unlink(path);
    snprintf(path, sizeof(path), "%s/b.txt", dir);
    unlink(path);
    rmdir(dir);
}

/* Status file in the shared folder: a symlink or hard link at the final or temp name is never
   written through. */
/* The epdg profile vpn_pps saves would stop a vpn_pps without the epdg adapter from starting. */
static void test_drop_lines(void)
{
    char conf[] = "{\"global_settings_version\":3}\n"
                  "{\"name\":\"ims\",\"owner\":\"RoveMgr\",\"adapter\":\"epdg\"}\n"
                  "{\"name\":\"work\",\"adapter\":\"iked\"}";
    assert(drop_lines_with(conf, "\"owner\":\"RoveMgr\"") == 1);
    assert(strcmp(conf, "{\"global_settings_version\":3}\n{\"name\":\"work\",\"adapter\":\"iked\"}") == 0);
    assert(drop_lines_with(conf, "\"owner\":\"RoveMgr\"") == 0);
    char last[] = "a\nRoveMgr";
    assert(drop_lines_with(last, "RoveMgr") == 1 && strcmp(last, "a\n") == 0);
}

static void test_write_replace(void)
{
    const char *victim = "/tmp/volte-status-victim", *status = "/tmp/volte-status-test",
               *tmp = "/tmp/volte-status-test.tmp";
    char buf[64];
    struct stat st;

    unlink(status);
    unlink(tmp);
    assert(write_file(victim, "keep", 0644) == 0);
    assert(symlink(victim, status) == 0);
    assert(link(victim, tmp) == 0);
    assert(write_file_replace(status, "state=idle\n", 0644) == 0);
    assert(read_file(victim, buf, sizeof(buf)) == 4 && strcmp(buf, "keep") == 0);
    assert(lstat(status, &st) == 0 && S_ISREG(st.st_mode) && st.st_nlink == 1);
    assert(read_file(status, buf, sizeof(buf)) > 0 && strcmp(buf, "state=idle\n") == 0);
    assert(access(tmp, F_OK) != 0);
    unlink(status);
    unlink(victim);
}

/* write() returning 0 can't be faked here (platform_file.c is linked, not included); test_patched_binaries
   covers it through platform_patch_write(). */
static void test_write_all(void)
{
    int p[2];
    char buf[16] = "";

    assert(pipe(p) == 0);
    assert(write_all(p[1], "abc", 3) == 0);
    close(p[1]);
    assert(read(p[0], buf, sizeof(buf)) == 3 && strcmp(buf, "abc") == 0);
    close(p[0]);
    assert(write_all(-1, "x", 1) == -1);
}

/* The "<key> <text>" list reader behind data/ims-ua and data/epdg-networks. */
static void test_list_file_find(void)
{
    const char *path = "/tmp/volte-list-test";
    char out[64], big[700];

    unlink(path);
    assert(list_file_find(path, "26201", out, sizeof(out)) == 0); /* no file */

    /* The key's own line beats a * line before it; comments, blank lines and a line without text are skipped. */
    assert(write_file(path, "# 26201 commented out\n\n26201\n* any network\n25099 other\n26201 own line\r\n", 0644) == 0);
    assert(list_file_find(path, "26201", out, sizeof(out)) == 1 && strcmp(out, "own line") == 0);
    assert(list_file_find(path, "26202", out, sizeof(out)) == 2 && strcmp(out, "any network") == 0);
    assert(list_file_find(path, "", out, sizeof(out)) == 0);
    assert(list_file_find(path, "#", out, sizeof(out)) == 2);

    /* Text that does not fit out counts as no line: the * line, then nothing. */
    assert(write_file(path, "* short\n26201 a longer text\n", 0644) == 0);
    assert(list_file_find(path, "26201", out, 8) == 2 && strcmp(out, "short") == 0);
    assert(list_file_find(path, "26201", out, 5) == 0);

    /* No * line, no own line. */
    assert(write_file(path, "25099 other\n", 0644) == 0);
    assert(list_file_find(path, "26201", out, sizeof(out)) == 0);

    /* A line over the 255-character buffer is skipped with its tail, which past character 255 reads like the key's
       line: at 280 characters that tail would fit out, at 600 it spans more reads. */
    for (size_t n = 280; n <= 600; n += 320)
    {
        memset(big, 'x', n);
        memcpy(big, "26202 ", 6);
        memcpy(big + 255, "26201 tail of a long line", 25);
        memcpy(big + n, "\n* any network\n", 16);
        assert(write_file(path, big, 0644) == 0);
        assert(list_file_find(path, "26201", out, sizeof(out)) == 2 && strcmp(out, "any network") == 0);
    }
    unlink(path);
}

int main(void)
{
    test_request();
    test_learned_domain();
    test_last_call();
    test_call_id();
    test_auto();
    test_apn();
    test_zip();
    test_write_replace();
    test_write_all();
    test_drop_lines();
    test_list_file_find();
    printf("test_volte_settings: OK\n");
    return 0;
}
