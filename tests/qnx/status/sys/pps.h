/* Stand-in for QNX's <sys/pps.h> decoder API, just what daemon_indicator.c uses, over a small model
   of PPS text: "[flags]name:encoding:value" lines, where an empty encoding is a string and "json"
   a JSON value. It stands in for libpps, so its answers on odd input (an empty buffer, a bad JSON
   attribute) are this fake's, not the library's: tests only use input where a missing or
   malformed value yields "no match" either way. Everything is static: include it from one TU. */
#ifndef FAKE_STATUS_SYS_PPS_H
#define FAKE_STATUS_SYS_PPS_H

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

typedef enum
{
    PPS_DECODER_OK = 0,
    PPS_DECODER_ERROR = 1
} pps_decoder_error_t;

enum
{
    FPPS_STR,
    FPPS_NUM,
    FPPS_OBJ,
    FPPS_ARR,
    FPPS_BAD
};

typedef struct fpps_node
{
    int type;
    char *name;
    char *str;
    struct fpps_node *kid, *next;
} fpps_node;

typedef struct
{
    fpps_node *root;
    fpps_node *cur;  /* the container pushed into */
    fpps_node *elem; /* the element goto_index() moved to */
} pps_decoder_t;

static fpps_node *fpps_new(int type, const char *name, const char *str)
{
    fpps_node *n = calloc(1, sizeof(*n));
    n->type = type;
    n->name = name ? strdup(name) : NULL;
    n->str = str ? strdup(str) : NULL;
    return n;
}

static void fpps_free(fpps_node *n)
{
    while (n)
    {
        fpps_node *next = n->next;
        fpps_free(n->kid);
        free(n->name);
        free(n->str);
        free(n);
        n = next;
    }
}

static const char *fpps_ws(const char *p)
{
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n')
        p++;
    return p;
}

static const char *fpps_json_string(const char *p, char **out)
{
    char buf[256];
    size_t n = 0;
    p++; /* opening quote */
    while (*p && *p != '"')
    {
        if (*p == '\\' && p[1])
            p++;
        if (n < sizeof(buf) - 1)
            buf[n++] = *p;
        p++;
    }
    if (*p != '"')
        return NULL;
    buf[n] = '\0';
    *out = strdup(buf);
    return p + 1;
}

/* Parses one JSON value at p into *out; NULL on malformed text. */
static const char *fpps_json(const char *p, const char *name, fpps_node **out)
{
    p = fpps_ws(p);
    if (*p == '"')
    {
        char *s = NULL;
        p = fpps_json_string(p, &s);
        if (!p)
            return NULL;
        *out = fpps_new(FPPS_STR, name, s);
        free(s);
        return p;
    }
    if (*p == '{' || *p == '[')
    {
        int obj = *p == '{';
        char close = obj ? '}' : ']';
        fpps_node *n = fpps_new(obj ? FPPS_OBJ : FPPS_ARR, name, NULL), **tail = &n->kid;
        p = fpps_ws(p + 1);
        while (*p != close)
        {
            char *key = NULL;
            fpps_node *v = NULL;
            if (obj)
            {
                if (*p != '"' || !(p = fpps_json_string(p, &key)))
                    goto bad;
                p = fpps_ws(p);
                if (*p != ':')
                    goto bad;
                p++;
            }
            p = fpps_json(p, key, &v);
            free(key);
            if (!p)
                goto bad;
            *tail = v;
            tail = &v->next;
            p = fpps_ws(p);
            if (*p == ',')
                p = fpps_ws(p + 1);
            else if (*p != close)
                goto bad;
        }
        *out = n;
        return p + 1;
    bad:
        fpps_free(n);
        return NULL;
    }
    {
        const char *start = p;
        while (*p && !strchr(",]} \t\r\n", *p))
            p++;
        if (p == start)
            return NULL;
        char *s = strndup(start, p - start);
        *out = fpps_new(FPPS_NUM, name, s);
        free(s);
        return p;
    }
}

static int pps_decoder_initialize(pps_decoder_t *d, char *buf)
{
    const char *p = buf ? buf : "";
    fpps_node *root = fpps_new(FPPS_OBJ, NULL, NULL), **tail = &root->kid;

    d->root = root;
    d->cur = root;
    d->elem = NULL;
    while (*p)
    {
        const char *eol = strchr(p, '\n');
        size_t len = eol ? (size_t)(eol - p) : strlen(p);
        char *line = strndup(p, len);
        char *q = line;
        p += len + (eol ? 1 : 0);
        if (*q == '[')
        {
            char *close = strchr(q, ']');
            if (!close)
            {
                free(line);
                continue;
            }
            q = close + 1;
        }
        char *c1 = *q == '@' ? NULL : strchr(q, ':');
        char *c2 = c1 ? strchr(c1 + 1, ':') : NULL;
        if (c2)
        {
            *c1 = *c2 = '\0';
            fpps_node *v = NULL;
            if (strcmp(c1 + 1, "json") == 0)
            {
                const char *end = fpps_json(c2 + 1, q, &v);
                if (!end || *fpps_ws(end))
                {
                    fpps_free(v);
                    v = fpps_new(FPPS_BAD, q, NULL);
                }
            }
            else if (c1[1] == '\0')
                v = fpps_new(FPPS_STR, q, c2 + 1);
            else
                v = fpps_new(FPPS_NUM, q, c2 + 1);
            *tail = v;
            tail = &v->next;
        }
        free(line);
    }
    return PPS_DECODER_OK;
}

static fpps_node *fpps_find(fpps_node *cur, const char *name, int type)
{
    if (!cur || !name)
        return NULL;
    for (fpps_node *n = cur->kid; n; n = n->next)
        if (n->name && strcmp(n->name, name) == 0 && (type < 0 || n->type == type))
            return n;
    return NULL;
}

static int pps_decoder_push(pps_decoder_t *d, const char *name)
{
    if (!name)
    {
        d->cur = d->root;
        return PPS_DECODER_OK;
    }
    fpps_node *n = fpps_find(d->cur, name, -1);
    if (!n)
        return PPS_DECODER_ERROR;
    d->cur = n;
    return PPS_DECODER_OK;
}

static int pps_decoder_push_object(pps_decoder_t *d, const char *name)
{
    fpps_node *n = fpps_find(d->cur, name, FPPS_OBJ);
    if (!n)
        return PPS_DECODER_ERROR;
    d->cur = n;
    return PPS_DECODER_OK;
}

static int pps_decoder_push_array(pps_decoder_t *d, const char *name)
{
    fpps_node *n = fpps_find(d->cur, name, FPPS_ARR);
    if (!n)
        return PPS_DECODER_ERROR;
    d->cur = n;
    return PPS_DECODER_OK;
}

static int pps_decoder_length(pps_decoder_t *d)
{
    int n = 0;
    for (fpps_node *k = d->cur ? d->cur->kid : NULL; k; k = k->next)
        n++;
    return n;
}

static int pps_decoder_goto_index(pps_decoder_t *d, int index)
{
    fpps_node *k = d->cur ? d->cur->kid : NULL;
    for (int i = 0; k && i < index; i++)
        k = k->next;
    if (!k)
        return PPS_DECODER_ERROR;
    d->elem = k;
    return PPS_DECODER_OK;
}

static int pps_decoder_get_string(pps_decoder_t *d, const char *name, const char **out)
{
    fpps_node *n = name ? fpps_find(d->cur, name, FPPS_STR) : d->elem;
    if (!n || n->type != FPPS_STR)
        return PPS_DECODER_ERROR;
    *out = n->str;
    return PPS_DECODER_OK;
}

static void pps_decoder_cleanup(pps_decoder_t *d)
{
    fpps_free(d->root);
    d->root = d->cur = d->elem = NULL;
}

#endif
