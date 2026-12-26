#include "carrier_ims_config.h"
#include "carrier_lookup.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <libxml/parser.h>
#include <libxml/tree.h>
#include <libxml/xpath.h>

int carrier_home_domain(const char *data_dir, int carrier_id, char *out, size_t max_len)
{
    char path[512];
    char line[256];

    if (!data_dir || !out || max_len == 0 || carrier_id <= 0)
        return -1;

    snprintf(path, sizeof(path), "%s/home-domains", data_dir);
    FILE *f = fopen(path, "r");
    if (!f)
        return -1;

    while (fgets(line, sizeof(line), f))
    {
        char *p = line;
        size_t len;

        while (*p == ' ' || *p == '\t')
            p++;
        if (*p == '#' || *p == '\r' || *p == '\n' || *p == '\0')
            continue;
        if (atoi(p) != carrier_id)
            continue;

        while (*p && *p != ' ' && *p != '\t')
            p++;
        while (*p == ' ' || *p == '\t')
            p++;

        len = strcspn(p, " \t\r\n");
        if (len == 0 || len + 1 > max_len)
        {
            fclose(f);
            return -1;
        }
        p[len] = '\0';
        snprintf(out, max_len, "%s", p);
        fclose(f);
        return 0;
    }

    fclose(f);
    return -1;
}

int carrier_ims_config_path(const char *mcc, const char *mnc, const char *gid1,
                            char *out_path, size_t max_len)
{
    if (!out_path || max_len == 0)
        return -1;

    int carrier_id = carrier_lookup_id(mcc, mnc, gid1);
    if (carrier_id > 0)
    {
        snprintf(out_path, max_len, "%s/imsconfig_%03d.xml", IMS_CONFIG_DIR, carrier_id);
        if (access(out_path, F_OK) == 0)
        {
            return 0;
        }
        snprintf(out_path, max_len, "%s/imsconfig_%d.xml", IMS_CONFIG_DIR, carrier_id);
        if (access(out_path, F_OK) == 0)
        {
            return 0;
        }
    }

    /* Fall back when the carrier id or its XML file is missing. */
    snprintf(out_path, max_len, "%s/imsconfig_0%s.xml", IMS_CONFIG_DIR, mnc);
    return (access(out_path, F_OK) == 0) ? 0 : -1;
}

int carrier_ims_config_allow_provisioning(const char *xml_path)
{
    if (!xml_path || xml_path[0] == '\0')
        return -1;

    xmlInitParser();

    xmlDocPtr doc = xmlReadFile(xml_path, NULL, XML_PARSE_NOBLANKS);
    if (!doc)
    {
        return -1;
    }

    xmlXPathContextPtr xpathCtx = xmlXPathNewContext(doc);
    if (!xpathCtx)
    {
        xmlFreeDoc(doc);
        return -1;
    }

    xmlXPathObjectPtr xpathObj = xmlXPathEvalExpression((const xmlChar *)"//AllowVoLteProvisioning", xpathCtx);
    if (!xpathObj)
    {
        xmlXPathFreeContext(xpathCtx);
        xmlFreeDoc(doc);
        return -1;
    }

    xmlNodeSetPtr nodes = xpathObj->nodesetval;
    int modified = 0;

    if (nodes && nodes->nodeNr > 0)
    {
        for (int i = 0; i < nodes->nodeNr; i++)
        {
            xmlNodeSetContent(nodes->nodeTab[i], (const xmlChar *)"enabled");
            modified = 1;
        }
    }

    int status = -1;
    if (modified)
    {
        if (xmlSaveFormatFileEnc(xml_path, doc, "UTF-8", 1) >= 0)
        {
            status = 0;
        }
    }

    xmlXPathFreeObject(xpathObj);
    xmlXPathFreeContext(xpathCtx);
    xmlFreeDoc(doc);

    return status;
}

int carrier_load_ir92(const char *data_dir, int carrier_id, const char *default_cfg,
                         char *out, size_t max_len)
{
    if (!default_cfg || !out || max_len == 0)
        return -1;

    if (data_dir && carrier_id > 0)
    {
        char path[512];
        snprintf(path, sizeof(path), "%s/ir92-%d", data_dir, carrier_id);

        FILE *f = fopen(path, "r");
        if (f)
        {
            size_t n = fread(out, 1, max_len, f);
            int too_big = (n == max_len);
            fclose(f);
            if (too_big)
                return -1;
            out[n] = '\0';
            if (strncmp(out, "@ir92\n", 6) == 0)
                return 0;
        }
    }

    if (strlen(default_cfg) >= max_len)
        return -1;
    strcpy(out, default_cfg);
    return 0;
}

static int has_whole_line(const char *text, const char *line, size_t len)
{
    const char *p = text;
    while (*p)
    {
        const char *eol = strchr(p, '\n');
        size_t cur = eol ? (size_t)(eol - p) : strlen(p);
        if (cur == len && strncmp(p, line, len) == 0)
            return 1;
        if (!eol)
            break;
        p = eol + 1;
    }
    return 0;
}

int carrier_ir92_applied(const char *actual, const char *expected)
{
    if (!actual || !expected || actual[0] == '\0')
        return 0;

    const char *p = strchr(expected, '\n');
    if (!p)
        return 0;
    p++;

    while (*p)
    {
        const char *eol = strchr(p, '\n');
        size_t len = eol ? (size_t)(eol - p) : strlen(p);
        if (len > 0 && !has_whole_line(actual, p, len))
            return 0;
        if (!eol)
            break;
        p = eol + 1;
    }
    return 1;
}
