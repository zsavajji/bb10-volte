/* Stock ims_rrm entry points. Odd addresses identify Thumb functions. */
stock_forward_to_modem = 0x11ec61;
stock_sip_send = 0x2ee2c5;
stock_uri_construct = 0x23ea95;
stock_uri_valid = 0x23c597;
stock_uri_destroy = 0x66141;
stock_set_header = 0x218e81;
stock_set_request_uri = 0x1b5d55;
/* PLT entries, entered in ARM mode: the ARM code, past any Thumb stub. tools/check_ims_sms_reply.py runs them. */
stock_clock = 0x5b57c;
stock_mutex_init = 0x5ab90;
stock_mutex_lock = 0x5af60;
stock_mutex_unlock = 0x5a8e4;
ims_sms_message = 0x1b5dc9;
ims_sms_header_count = 0x218587;
ims_sms_get_header = 0x218575;
ims_sms_string_size = 0x1ffa95;

SECTIONS
{
    .hook_send 0x7ca8c : { *(.hook_send) }
    .hook_receive 0xdb5a4 : { *(.hook_receive) }
    .hook_header 0x2ee3c6 : { *(.hook_header) }
    /* The zero-filled end of the last executable page. */
    .sms_reply 0x450a58 : { *(.text*) *(.rodata*) }
    /* A fresh zero-filled page beyond stock BSS and other add-on scratch words. */
    .sms_state 0x4a3000 (NOLOAD) : { *(.bss*) }
    /DISCARD/ : { *(.ARM.exidx*) *(.ARM.extab*) *(.comment) *(.note*) }
}
ASSERT(SIZEOF(.hook_receive) == 4 && SIZEOF(.hook_send) == 4 &&
       SIZEOF(.hook_header) == 4, "unexpected hook size")
ASSERT(SIZEOF(.sms_reply) <= 0x5a8, "payload exceeds executable page")
ASSERT(SIZEOF(.sms_state) <= 0x1000, "context exceeds its BSS page")
ASSERT(SIZEOF(.data) == 0 && SIZEOF(.got) == 0, "payload must be position independent")
