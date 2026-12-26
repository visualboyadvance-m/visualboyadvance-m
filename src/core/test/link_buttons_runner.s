@ link_buttons_runner.cpp's game: its kGameCode is this, from start on.
@ clang --target=armv4t-none-eabi -c link_buttons_runner.s
.syntax unified
.arm
.text
.global _start
_start:
    b start
    .space 0xc0 - 4
start:
    mov r0, #0x04000000
    mov r1, #0
    strh r1, [r0]              @ DISPCNT: the backdrop only
    add r2, r0, #0x100
    strh r1, [r2, #0x34]       @ RCNT: serial
    ldr r1, =0x2003
    strh r1, [r2, #0x28]       @ SIOCNT: multiplayer, 115200
    mov r3, #0x03000000
    mov r4, #0                 @ frames
    mov r9, #0x0e000000
    ldrb r5, [r9]              @ the save's first byte
    strb r5, [r3, #12]
frame:
1:  ldrh r5, [r0, #6]
    cmp r5, #160
    bne 1b
3:  ldrh r5, [r2, #0x28]       @ not in the middle of a transfer
    tst r5, #0x80
    bne 3b
    ldrh r5, [r2, #0x20]       @ what the last transfer brought
    strh r5, [r3]
    ldrh r5, [r2, #0x22]
    strh r5, [r3, #2]
    ldrh r5, [r2, #0x24]
    strh r5, [r3, #4]
    ldrh r5, [r2, #0x26]
    strh r5, [r3, #6]
    add r4, r4, #1
    str r4, [r3, #8]
    ldrh r6, [r2, #0x28]
    mov r7, r6, lsr #4
    and r7, r7, #3             @ this player's number
    strb r7, [r3, #13]
    mov r8, #0x05000000
    add r5, r7, r7, lsl #3
    add r5, r5, #1             @ its colour: 1, 10, 19, 28
    strh r5, [r8]
    ldrh r5, [r2, #0x30]       @ KEYINPUT
    mvn r5, r5
    lsl r5, r5, #22
    lsr r5, r5, #22
    tst r5, #8                 @ Start: save
    addne r8, r7, #0x40
    strbne r8, [r9, #1]
    orr r5, r5, #0x4000
    strh r5, [r2, #0x2a]       @ to send: the buttons held
    and r7, r6, #0x0c
    cmp r7, #8                 @ the first player, all ready: start
    orreq r6, r6, #0x80
    strheq r6, [r2, #0x28]
2:  ldrh r5, [r0, #6]
    cmp r5, #160
    beq 2b
    b frame
    .ltorg
    .ascii "SRAM_V113\0\0\0"
