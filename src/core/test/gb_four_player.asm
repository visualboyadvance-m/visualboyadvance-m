; A game for the Game Boy's Four Player Adapter, for link.gb4.* (see
; gb_four_player_p0.script): each player's buttons go to all of them.
;   rgbasm -o gb_four_player.o gb_four_player.asm
;   rgblink -d -x -o gb_four_player.gb gb_four_player.o && rgbfix -v -t GB4PLAYER gb_four_player.gb
;
; It polls the serial port and answers the adapter's pings; Start on any Game
; Boy starts the packets of 4 bytes from each player: the buttons held, the
; player's number, the packets so far, and the sum of the last packet, which
; has all that the others sent.

DEF rP1 EQU $ff00
DEF rSB EQU $ff01
DEF rSC EQU $ff02

SECTION "RAM", WRAM0[$c000]
wData:      ds 1 ; 1 once the packets have started
wPlace:     ds 1 ; of the next byte in the packet
wStatus:    ds 1 ; from the last ping: who is connected (1 << 4 + n) | number
wButtons:   ds 1 ; Down, Up, Left, Right, Start, Select, B, A
wStarts:    ds 1 ; how many of the adapter's $cc
SECTION "Packet", WRAM0[$c010]
wPacket:    ds 16 ; the last (or this) one: 4 bytes from each player
wCount:     ds 2  ; packets
SECTION "Reply", WRAM0[$c030]
wReply:     ds 4

SECTION "Header", ROM0[$100]
    nop
    jp Start
    ds $150 - @, 0

Start:
    di
    ld sp, $fffe
    xor a
    ld hl, $c000
    ld b, $80
.clear
    ld [hl+], a
    dec b
    jr nz, .clear
    ld hl, wReply
    ld a, $88
    ld [hl+], a
    ld [hl+], a
    ld a, $28 ; F-1 Race's pace: a packet every 25 ms
    ld [hl+], a
    ld [hl], 4
    xor a
    ldh [rSB], a

Listen:
    ld a, $80 ; the adapter clocks
    ldh [rSC], a
.wait
    ldh a, [rSC]
    bit 7, a
    jr nz, .wait
    ldh a, [rSB]
    ld b, a
    ld a, [wData]
    or a
    jr nz, .data

    ld a, b
    cp $fe ; a ping's first byte
    jr nz, .notPing
    xor a
    ld [wPlace], a
.notPing
    ld a, b
    cp $cc
    jr nz, .status
    ld a, [wStarts]
    inc a
    ld [wStarts], a
    cp 4
    jr nz, .answer
    ld a, 1
    ld [wData], a
    xor a
    ld [wPlace], a
    ldh [rSB], a
    ld hl, wReply
    REPT 4
    ld [hl+], a
    ENDR
    jr Listen
.status
    ld a, [wPlace]
    cp 3
    jr nz, .answer
    ld a, b
    ld [wStatus], a
    jr .answer
.data
    ld a, [wPlace]
    add LOW(wPacket)
    ld l, a
    ld h, HIGH(wPacket)
    ld [hl], b

.answer ; goes over with the next byte
    ld a, [wPlace]
    ld c, a
    cp 4
    ld a, 0
    jr nc, .put
    ld a, c
    add LOW(wReply)
    ld l, a
    ld h, HIGH(wReply)
    ld a, [hl]
.put
    ldh [rSB], a
    inc c
    ld a, c
    ld [wPlace], a
    ld a, [wData]
    or a
    ld a, 4
    jr z, .length
    ld a, 16
.length
    cp c
    jr nz, Listen

    ; the packet is over: the next one's answer
    xor a
    ld [wPlace], a
    ld hl, wCount
    inc [hl]
    jr nz, .counted
    inc hl
    inc [hl]
.counted
    ld a, $20
    ldh [rP1], a
    REPT 2
    ldh a, [rP1]
    ENDR
    cpl
    and $0f
    swap a
    ld b, a
    ld a, $10
    ldh [rP1], a
    REPT 4
    ldh a, [rP1]
    ENDR
    cpl
    and $0f
    or b
    ld [wButtons], a
    ld b, a
    ld a, [wData]
    or a
    jr nz, .send
    bit 3, b
    jp z, Listen
    ld a, $aa ; starts the packets
    ld hl, wReply
    REPT 4
    ld [hl+], a
    ENDR
    jp Listen
.send
    ld hl, wPacket
    xor a
    REPT 16
    add [hl]
    inc hl
    ENDR
    ld c, a
    ld hl, wReply
    ld [hl], b
    inc hl
    ld a, [wStatus]
    and $0f
    ld [hl+], a
    ld a, [wCount]
    ld [hl+], a
    ld [hl], c
    jp Listen
