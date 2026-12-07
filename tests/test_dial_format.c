/* Host test for src/dial_format.c: names and letters of the dial format, selection and automatic state. */
#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "dial_format.h"

int main(void)
{
    static const struct
    {
        dial_format_t format;
        const char *name;
        char letter;
    } formats[] = {{DIAL_TEL, "tel", 't'}, {DIAL_SIP_IMSI, "sip-imsi", 'i'}, {DIAL_SIP_LEARNED, "sip-learned", 'l'}};
    dial_format_t f = DIAL_TEL;

    for (unsigned i = 0; i < sizeof(formats) / sizeof(formats[0]); i++)
    {
        f = (dial_format_t)-1;
        assert(strcmp(dial_format_name(formats[i].format), formats[i].name) == 0);
        assert(dial_format_from_name(formats[i].name, &f) && f == formats[i].format);
        assert(dial_format_letter(formats[i].format) == formats[i].letter);
        f = (dial_format_t)-1;
        assert(dial_format_from_letter(formats[i].letter, &f) && f == formats[i].format);
    }

    /* An unknown name or letter is refused and leaves the format alone. */
    f = DIAL_SIP_IMSI;
    assert(!dial_format_from_name("bogus", &f) && f == DIAL_SIP_IMSI);
    assert(!dial_format_from_name("", &f) && !dial_format_from_name("TEL", &f) && !dial_format_from_name("auto", &f));
    assert(!dial_format_from_name(NULL, &f) && f == DIAL_SIP_IMSI);
    assert(!dial_format_from_letter('x', &f) && !dial_format_from_letter('\0', &f) && f == DIAL_SIP_IMSI);

    assert(strcmp(dial_selection_name(DIAL_SELECT_AUTO), "auto") == 0);
    assert(strcmp(dial_selection_name(DIAL_SELECT_MANUAL), "manual") == 0);
    assert(strcmp(dial_selection_name(DIAL_SELECT_OFF), "off") == 0);
    assert(strcmp(dial_auto_state_name(DIAL_AUTO_TESTING), "testing") == 0);
    assert(strcmp(dial_auto_state_name(DIAL_AUTO_CONFIRMED), "confirmed") == 0);
    assert(strcmp(dial_auto_state_name(DIAL_AUTO_OFF), "off") == 0);

    /* The order is tel, sip-learned (only when it differs), sip-imsi. */
    assert(dial_format_auto_next(NULL, false, &f) && f == DIAL_TEL);
    assert(dial_format_auto_next("t", true, &f) && f == DIAL_SIP_LEARNED);
    assert(dial_format_auto_next("tl", true, &f) && f == DIAL_SIP_IMSI);
    assert(dial_format_auto_next("t", false, &f) && f == DIAL_SIP_IMSI);
    assert(!dial_format_auto_next("tli", true, &f));
    assert(!dial_format_auto_next("ti", false, &f));

    puts("ok   test_dial_format");
    return 0;
}
