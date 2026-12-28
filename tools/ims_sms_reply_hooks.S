/* Thumb hooks for the supported 4,787,852-byte ims_rrm. Addresses are ELF VMAs. */
.syntax unified
.thumb

.section .hook_receive,"ax"
    bl remember_delivery
.section .hook_send,"ax"
    bl send_delivery_report
.section .hook_header,"ax"
    bl add_reply_header
.text

/* onSmsRaw has accepted the message and is about to notify the modem.
 * r9 is its IMS context. [sp+68] is 0 for 3GPP and 1 for 3GPP2. r1 is the notification: a 4-byte message
 * header, a 4-byte TLV header, then the copy of the RPDU that the modem process gets.
 */
.thumb_func
remember_delivery:
    push {r0-r4, lr}
    ldr r0, [sp, #92]
    cbnz r0, 1f
    mov r0, r9
    adds r1, #8                    /* inbound RPDU */
    mov r2, r8                     /* inbound RPDU length */
    ldr r3, [sp, #828]             /* wrapper for the received SIP MESSAGE */
    bl ims_sms_remember
1:
    pop {r0-r4, lr}
    b.w stock_forward_to_modem

/* ImsApiSmsSend::process calls the stock send method via r9. Preserve the stock
 * route when there is no matched report context or the gateway URI won't parse.
 */
.thumb_func
send_delivery_report:
    push {r4-r8, r10-r11, lr}
    add r10, sp, #32               /* stock caller's stack argument area */
    mov r5, r0                     /* send object */
    mov r6, r1                     /* sender identity */
    mov r8, r2                     /* stock To URI */
    ldr r0, [r4, #128]             /* 0 is 3GPP */
    cbnz r0, .Lstock_send
    adr r0, .Lsend_origin
    ldm r0, {r1, r2}
    sub r0, r0, r1
    add r0, r0, r2                 /* relocated stock 3GPP send method address */
    cmp r9, r0
    bne .Lstock_send

    /* 24 bytes of stack arguments, 128 bytes for the stock URI object,
     * and a 384-byte reply context (Call-ID then gateway URI).
     */
    sub sp, #536
    mov r0, r7
    ldr r1, [r10, #4]
    ldrb r2, [r10, #8]
    add r3, sp, #152
    bl ims_sms_take
    cbz r0, .Lfree_frame
    add r0, sp, #24
    add r1, sp, #344
    bl stock_uri_construct
    add r0, sp, #24
    bl stock_uri_valid
    cbz r0, .Lfree_uri

    ldm.w r10, {r0-r3, r12}
    add r3, sp, #152               /* optional arg 8 carries our Call-ID */
    stm.w sp, {r0-r3, r12}
    mov r0, r5
    mov r1, r6
    add r2, sp, #24
    mov r3, r2                     /* both To and Request-URI */
    blx r9
.Lreply_sent:
    mov r5, r0
    add r0, sp, #24
    bl stock_uri_destroy
    mov r0, r5
    add sp, #536
    pop {r4-r8, r10-r11, pc}

.Lfree_uri:
    add r0, sp, #24
    bl stock_uri_destroy
.Lfree_frame:
    add sp, #536
.Lstock_send:
    mov r0, r5
    mov r1, r6
    mov r2, r8
    add r3, r10, #800              /* stock Request-URI object */
    pop {r4-r8, r10-r11, lr}
    bx r9

.balign 4
.Lsend_origin:
    .word .Lsend_origin, stock_sip_send

/* In the 3GPP builder, attach the original Call-ID just before setting the URI.
 * The saved caller LR identifies our send call. For every other caller the
 * formerly unused argument keeps its stock meaning.
 */
.thumb_func
add_reply_header:
    ldr r2, [sp, #108]             /* saved return address of stock_sip_send */
    adr.w r3, .Lreply_sent
    adds r3, #1
    cmp r2, r3
    bne 1f
    ldr r2, [sp, #124]             /* arg 8 */
    cbz r2, 1f
    push {r0-r2, lr}
    adr r1, .Lreply_header
    bl stock_set_header
    pop {r0-r2, lr}
1:
    b.w stock_set_request_uri

.balign 4
.Lreply_header:
    .asciz "In-Reply-To"
.balign 4

/* Thumb callers enter the stock libc PLT entries in ARM mode. */
.macro arm_plt name, target
.global \name
.hidden \name
.thumb_func
\name:
    adr r3, .Ldelta\@
    ldr r12, [r3]
    add r12, r3
    bx r12
    .balign 4
.Ldelta\@:
    .word \target - .Ldelta\@
.endm
arm_plt ims_sms_clock, stock_clock
arm_plt ims_sms_mutex_init, stock_mutex_init
arm_plt ims_sms_mutex_lock, stock_mutex_lock
arm_plt ims_sms_mutex_unlock, stock_mutex_unlock
