# Advance Wars link-test fixtures

`advancewars_p0.sav` and `advancewars_p1.sav` are the battery saves
`emerald_link_runner` boots the two players from in the
`link.advancewars.*` tests. The ROM itself is commercial and is never
bundled: the tests take the path of a US Advance Wars (AWRE, rev 0) from
the `TEST_ADVANCE_WARS_ROM` cache variable.

## Provenance

Both saves were made for these tests, from a new game, under the runner:

    emerald_link_runner --mode ipc --link none --no-rtc --flash-size 0x10000 \
        --rom <Advance Wars> --sav0 none --sav1 none \
        --script0 advancewars_newgame_p0.script \
        --script1 advancewars_newgame_p1.script --dump <dir> --speed 0

The scripts enter a name (TEST for player 0, PEER for player 1), answer
Nell's introduction, start a Vs. Mode battle on the first map and save it
from the map menu; the battery each game then holds is the fixture
(`<dir>/p0_vs.sav`, `<dir>/p1_vs.sav`). Nothing is linked yet, so the
frame-counted input gives the same bytes on every run: the command above
reproduces both files exactly. They hold nothing but that: the names, the
default options and the suspended Vs. Mode battle (which is why the games
boot to Select Mode with Vs. Mode CONTINUE under the cursor). Each is
65536 bytes, the game's 512 Kbit flash, and is loaded read-only.

## Scenario

**versus** (`advancewars_versus_p0/p1.script`, from
`advancewars_link.script`): both players open Link Mode, Multi-Pak. In
the lobby each waits for the other's name to arrive (PEER as 2P on
player 0, TEST as 1P on player 1), then player 0 starts a battle on Brace
Range with the default COs and rules, and player 1 stalls for 1.5 s, as a
window that loses focus with pause-when-inactive would. Player 0 (Orange
Star) moves its first infantry from (1,6) to (1,4) and ends the turn;
player 1 waits until that move has arrived in its own copy of the unit
table, then moves its first infantry from (11,4) to (11,5) and ends its
turn; player 0 waits for that move in turn. Both check that day 2 has
begun. Over the IPC link and the socket link:
`link.advancewars.versus.<ipc|socket>`.

The scripts navigate by the game's state in RAM (its screen handler, the
Select Mode wheel, the lobby roster, the unit tables, whose turn it is,
the day; the addresses are in the scripts' comments), not by frame
counts, so they tolerate the links' timing differences. They depend on
these saves, though: other saves need new scripts.

## Link types

The battle runs over the cable on the IPC and the socket link, played
from the ROM or replayed from the recording, and the socket recording
again over a link with 50 ms each way.

**Single-Pak** link play: the other GBAs boot the game over the cable
from the BIOS, with no cartridge. Only player 0's save is used.
`link.advancewars.singlepak.<ipc|socket|rollback>` plays it from the ROM
with the runner's `--no-cartridge` (player 1 has none, and the built-in
BIOS receives the game), up to a turn of each. There is no recording of
it: `link.ipc.multiboot` and `link.socket.multiboot` send a program and
normal mode words of their own.

Not covered:

- **Wireless Adapter**: Advance Wars has no support for it (the ROM has
  no RFU library; Emerald's names its `RFU_V1026`).
- **Trade Maps**: it trades Design Room maps, and these saves have none
  ("There is no one to send map data to.").

## Recording

Without the ROM the tests replay `advancewars_versus_p{0,1}.linktrace.gz`,
made with the runner's `--capture` over the socket link from the ROM,
saves and scripts above:

    emerald_link_runner --mode socket --rom <Advance Wars> --no-rtc \
        --sav0 advancewars_p0.sav --sav1 advancewars_p1.sav \
        --script0 advancewars_versus_p0.script \
        --script1 advancewars_versus_p1.script \
        --dump <dir> --speed 0 --timeout 2000 --capture advancewars_versus

They hold no ROM data, only the games' link register writes and what
each of the 4115 transfers delivered (see emerald-fixtures.md for the
format); none of their 16-byte runs of transferred data occurs in the
ROM. The game clocks a transfer about every half frame for as long as
the session lasts, idle words (0x7FFF) included, and its slave rewrites
SIOCNT with the same value after each one; the replay does not count
such a rewrite as a new session, so the recording is three sessions, not
four thousand. `link.advancewars.versus.socket.latency` keeps the first
400 transfers of each (`--session-transfers 400`): the lobby, where the
names cross.

New scripts or saves need a new recording: capture again and replace
both files. Player 1's port must not change its mode during a transfer in
it, which a replay does not get at the same place: a `W ... c` event less
than 6044 cycles before a `C` one (over the IPC link the game does that).
