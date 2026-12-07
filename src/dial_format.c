#include "dial_format.h"

#include <string.h>

char volte_mode_letter(const char *mode)
{
    if (!mode)
        return 0;
    if (strcmp(mode, "tel") == 0)
        return 't';
    if (strcmp(mode, "sip-imsi") == 0)
        return 'i';
    if (strcmp(mode, "sip-learned") == 0)
        return 'l';
    return 0;
}

const char *volte_mode_from_letter(char letter)
{
    return letter == 't' ? "tel" : letter == 'i' ? "sip-imsi" : letter == 'l' ? "sip-learned" : NULL;
}

const char *volte_auto_next(const char *failed, int learned_differs)
{
    if (!failed)
        failed = "";
    if (!strchr(failed, 't'))
        return "tel";
    if (learned_differs && !strchr(failed, 'l'))
        return "sip-learned";
    if (!strchr(failed, 'i'))
        return "sip-imsi";
    return NULL;
}
