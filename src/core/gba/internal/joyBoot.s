@ The GBA's side of a GameCube starting a game on it, for the built-in BIOS: the
@ GBA has no cartridge, and the GameCube sends it a program over the JOY bus.
@ CPUInit() puts it in the BIOS at kJoyBootAddress, and CPUReset() starts it.
@
@ The GameCube, whose every command is answered with JOYSTAT too:
@   RESET          answered with 0x08: a word can be read (it is 0)
@   STATUS         0x18: the key is there
@   READ           the key, which is a random number ^ "sedo"
@   WRITE          the program's size, with a checksum, ^ "Kawa" or "sedo"
@   WRITE...       the program; its first 0xC0 bytes are plain, the others
@                  encrypted. Each time JOYSTAT has 0x20, and 0x10 as well
@                  after every other word.
@   WRITE          a CRC and the size, encrypted
@   READ           the product of the program's words at 0x1F8 and 0x1FC, by
@                  which the GameCube knows that it worked
@ and the program starts, at 0x020000E0.
@
@ The words are in joyBoot.h. To make it from this file:
@   tools/joyboot.py (needs clang)

        .arm
        .equ    TM0CNT, 0x00            @ from 0x04000100
        .equ    TM0CTL, 0x02
        .equ    TM1CNT, 0x04
        .equ    TM1CTL, 0x06
        .equ    RCNT, 0x34
        .equ    JOYCNT, 0x40
        .equ    JOY_RECV, 0x50
        .equ    JOY_TRANS, 0x54
        .equ    JOYSTAT, 0x58
        .equ    GOT_RESET, 1            @ JOYCNT
        .equ    GOT_WORD, 2
        .equ    SENT_WORD, 4
        .equ    TIMEOUT, 0x1100         @ in 1024 cycles: 16 frames

@ r4: 0x04000100, r5: the key, r6: the program's size, r7: how much of it is
@ here, r8: 0x02000000, r9: the CRC, r10: its polynomial
start:
        mov     r4, #0x04000000
        mov     r8, #0x02000000

        @ The words on the screen, in mode 3: 160 by 8 pixels at 40, 76.
        ldr     r0, =0x0403
        strh    r0, [r4]
        ldr     r1, =0x06000000 + (76 * 240 + 40) * 2
        adr     r2, picture
        ldr     r9, =0x7fff
        mov     r6, #8                  @ rows
row:
        mov     r7, #5                  @ words in one
word:
        ldr     r3, [r2], #4
        mov     r5, #32
pixel:
        movs    r3, r3, lsl #1
        movcs   r0, r9
        movcc   r0, #0
        strh    r0, [r1], #2
        subs    r5, r5, #1
        bne     pixel
        subs    r7, r7, #1
        bne     word
        add     r1, r1, #160
        subs    r6, r6, #1
        bne     row

        add     r4, r4, #0x100
        ldr     r10, =0xa1c1
        mov     r0, #0xc000             @ the JOY bus
        strh    r0, [r4, #RCNT]
        mov     r0, #0x80               @ a timer for the random number
        strh    r0, [r4, #TM1CTL]

        @ Nothing under way: until the GameCube resets the GBA.
idle:
        mov     r0, #0
        str     r0, [r4, #JOY_TRANS]
        strh    r0, [r4, #JOYSTAT]
        ldr     r0, [r4, #JOY_RECV]
        mov     r0, #GOT_RESET | GOT_WORD | SENT_WORD
        strh    r0, [r4, #JOYCNT]
wait_reset:
        ldrh    r0, [r4, #JOYCNT]
        tst     r0, #GOT_RESET
        beq     wait_reset
        mov     r0, #GOT_RESET | GOT_WORD | SENT_WORD
        strh    r0, [r4, #JOYCNT]

        @ The key. The GameCube takes none with a byte of 0, or without bit
        @ 15.
        ldrh    r0, [r4, #TM1CNT]
        ldr     r1, =0x41c64e6d
        mul     r5, r0, r1
        eor     r5, r5, r5, lsr #13
        ldr     r1, =0x01018101
        orr     r5, r5, r1
        str     r5, [r4, #JOY_TRANS]
        mov     r0, #0x10
        strh    r0, [r4, #JOYSTAT]
        ldr     r1, =0x6f646573         @ "sedo"
        eor     r5, r5, r1
        mov     r0, #SENT_WORD
        bl      wait

        @ The size: in units of 8 bytes, without the first 0x200.
        bl      receive
        ldr     r1, =0x6f646573
        tst     r0, #0x200
        ldreq   r1, =0x6177614b         @ "Kawa"
        eor     r0, r0, r1
        add     r1, r0, r0, lsr #8
        add     r1, r1, r0, lsr #16
        orr     r1, r1, #0x80
        eor     r1, r1, r0, lsr #24
        tst     r1, #0xff
        bne     idle
        and     r6, r0, #0x7f
        and     r1, r0, #0x7f00
        orr     r6, r6, r1, lsr #1
        tst     r0, #0x10000
        orrne   r6, r6, #0x4000
        mov     r6, r6, lsl #3
        add     r6, r6, #0x200
        cmp     r6, #0x40000
        bhi     idle
        mov     r0, #0x20
        strh    r0, [r4, #JOYSTAT]
        mov     r7, #0
        ldr     r9, =0x15a0

        @ The program, and the word after it.
next:
        bl      receive
        cmp     r7, #0xc0
        blo     store
        ldr     r1, =0x6177614b
        mul     r2, r5, r1
        add     r5, r2, #1
        eor     r0, r0, r5
        add     r1, r8, r7
        rsb     r1, r1, #0
        eor     r0, r0, r1
        ldr     r1, =0x20796220         @ " by "
        eor     r0, r0, r1
        cmp     r7, r6
        beq     finish
        mov     r1, #32
        mov     r2, r0
crc:
        eor     r3, r9, r2
        mov     r9, r9, lsr #1
        tst     r3, #1
        eorne   r9, r9, r10
        mov     r2, r2, lsr #1
        subs    r1, r1, #1
        bne     crc
store:
        str     r0, [r8, r7]
        tst     r7, #4
        moveq   r0, #0x30
        movne   r0, #0x20
        strh    r0, [r4, #JOYSTAT]
        add     r7, r7, #4
        b       next

finish:
        orr     r9, r9, r6, lsl #16
        cmp     r0, r9
        bne     idle
        ldr     r0, [r8, #0x1f8]
        ldr     r1, [r8, #0x1fc]
        mul     r2, r0, r1
        str     r2, [r4, #JOY_TRANS]
        mov     r0, #0
        strh    r0, [r4, #JOYSTAT]
        mov     r0, #SENT_WORD
        bl      wait

        @ Starts it, with everything but the program and the JOY bus mode
        @ cleared.
        ldr     r0, =0xea000036         @ b 0x020000e0
        str     r0, [r8]
        mov     r0, #1                  @ how it was started: the JOY bus
        strb    r0, [r8, #0xc4]
        mov     r0, #0
        strh    r0, [r4, #TM0CTL]
        strh    r0, [r4, #TM1CTL]
        mov     r0, #0xde
        swi     0x010000                @ RegisterRamReset
        ldr     r1, =0x03007ffa
        mov     r0, #1                  @ to 0x02000000
        strb    r0, [r1]
        swi     0x000000                @ SoftReset

@ The word that comes next, in r0
receive:
        mov     r11, lr
        mov     r0, #GOT_WORD
        bl      wait
        ldr     r0, [r4, #JOY_RECV]
        bx      r11

@ Waits for the bit r0 of JOYCNT, and clears it. Starts over when there is a
@ reset, or nothing for some time.
wait:
        mov     r1, #0
        strh    r1, [r4, #TM0CTL]
        strh    r1, [r4, #TM0CNT]
        mov     r1, #0x83
        strh    r1, [r4, #TM0CTL]
wait_more:
        ldrh    r1, [r4, #JOYCNT]
        tst     r1, #GOT_RESET
        bne     idle
        tst     r1, r0
        bne     waited
        ldrh    r1, [r4, #TM0CNT]
        cmp     r1, #TIMEOUT
        blo     wait_more
        b       idle
waited:
        strh    r0, [r4, #JOYCNT]
        bx      lr

        .ltorg
picture:
