#include "dial_format.h"

#include <string.h>
#include <stdbool.h>

static const struct
{
    dial_format_t format;
    const char *name;
    char letter;
} g_formats[] = {
    {DIAL_TEL, "tel", 't'},
    {DIAL_SIP_IMSI, "sip-imsi", 'i'},
    {DIAL_SIP_LEARNED, "sip-learned", 'l'},
};

#define N_FORMATS (sizeof(g_formats) / sizeof(g_formats[0]))

const char *dial_format_name(dial_format_t format)
{
    for (size_t i = 0; i < N_FORMATS; i++)
        if (g_formats[i].format == format)
            return g_formats[i].name;
    return "unknown";
}

bool dial_format_from_name(const char *name, dial_format_t *format)
{
    if (!name)
        return false;
    for (size_t i = 0; i < N_FORMATS; i++)
        if (strcmp(name, g_formats[i].name) == 0)
        {
            *format = g_formats[i].format;
            return true;
        }
    return false;
}

char dial_format_letter(dial_format_t format)
{
    for (size_t i = 0; i < N_FORMATS; i++)
        if (g_formats[i].format == format)
            return g_formats[i].letter;
    return 0;
}

bool dial_format_from_letter(char letter, dial_format_t *format)
{
    if (letter == 0)
        return false;
    for (size_t i = 0; i < N_FORMATS; i++)
        if (g_formats[i].letter == letter)
        {
            *format = g_formats[i].format;
            return true;
        }
    return false;
}

bool dial_format_auto_next(const char *failed, bool learned_differs, dial_format_t *next)
{
    if (!failed)
        failed = "";
    if (!strchr(failed, 't'))
        *next = DIAL_TEL;
    else if (learned_differs && !strchr(failed, 'l'))
        *next = DIAL_SIP_LEARNED;
    else if (!strchr(failed, 'i'))
        *next = DIAL_SIP_IMSI;
    else
        return false;
    return true;
}

const char *dial_selection_name(dial_selection_t selection)
{
    switch (selection)
    {
    case DIAL_SELECT_AUTO:
        return "auto";
    case DIAL_SELECT_MANUAL:
        return "manual";
    case DIAL_SELECT_OFF:
        return "off";
    }
    return "unknown";
}

const char *dial_auto_state_name(dial_auto_state_t state)
{
    switch (state)
    {
    case DIAL_AUTO_TESTING:
        return "testing";
    case DIAL_AUTO_CONFIRMED:
        return "confirmed";
    case DIAL_AUTO_OFF:
        return "off";
    }
    return "unknown";
}
