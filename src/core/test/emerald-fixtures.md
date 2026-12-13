# Emerald link-test fixtures

`emerald.sav` is the battery save `emerald_link_runner` boots both players
from in the `link.emerald.*` tests. The ROM itself is commercial and is
never bundled: the tests take the path of a US Pokémon Emerald (BPEE,
rev 0) from the `VBAM_TEST_EMERALD_ROM` cache variable.

## Provenance

`emerald.sav` is derived from the scrubbed fixture of the
[rhome](https://github.com/rdennings/rhome) repository
(`fixtures/emerald.sav`), used under its **GPL-3.0** license. That save
is a real playthrough whose personal data the upstream project removed
before publishing: the trainer name is `TEST`, the TIDs/SIDs are
randomized and the backup slots are overwritten. It had a level-11
Treecko ("Tree CO.") in the party and a level-20 Kirlia in box 1.

The upstream file does not walk: its overworld ignores injected input,
apparently because an external transfer tool edited it. So it was
played forward under the runner, the Kirlia was withdrawn into the
party, and the game saved itself on the second floor of a Pokémon
Center (map group 8, number 5; the player at (9,11)). That in-game save
is the fixture. Battery dumps only make a usable fixture when they are
taken after one of the game's own saves: the game writes flash only
there.

The file is exactly 131072 bytes (0x20000), the Emerald flash-save size
VBA-M loads (`CPUReadBatteryFile` in `gba.cpp`). It is loaded read-only:
the runner never writes it back, and `savewrite` sends battery dumps to
the dump directory instead.

## Scenarios

Both players boot the same save. `emerald_club.script` is the shared
start: CONTINUE, walk to the Cable Club desk and open its menu.

- **trade** (`emerald_trade_room_p0/p1.script`): both enter the Trade
  Center and take the seats; player 1 offers its Treecko, player 2 its
  Kirlia. Each side checks the nickname that arrived in its party, then
  both cancel out of the trade screen and return to the room.
- **battle** (`emerald_battle_room_p0/p1.script`): both enter the
  Colosseum for a single battle and stand on the markers. Player 2
  fights one turn, then picks RUN, which forfeits a link battle. Each
  side checks `gBattleOutcome` (won / lost), and both return to the
  room.

Each scenario runs over the cable and over the Wireless Adapter, on the
IPC link and the socket link (`link.emerald.<scenario>.<ipc|socket>`,
`link.emerald.<scenario>.rfu.<ipc|socket>`). The wireless ones over
sockets are only registered with `-DVBAM_TEST_EMERALD_RFU_SOCKET=ON`:
about one session in fifteen breaks down there where the games leave the
lobby for the room. The way to the room is all that differs:

- over the cable (`emerald_<scenario>_p0/p1.script`) the desk's menu
  links the two games, and player 2 stalls for 1.5 s in the Trade
  Center, as a window that loses focus with pause-when-inactive would;
- with the adapter (`emerald_rfu_<scenario>_p0/p1.script`, from
  `emerald_rfu_club.script`) the same desk runs the Direct Corner: after
  the save, player 1 becomes the group's LEADER and player 2 joins it.
  There is no stall: the adapter's link carries a session over a few
  hundred milliseconds of one, not 1.5 s.

The scripts navigate by the
game's own state (map, player position, menu cursors and callbacks in
RAM; the addresses are in the scripts' comments and the runner's
`--player-obj`, `--player-avatar` and `--link-objs` defaults), not by
frame counts, so they tolerate timing differences between the links.
They depend on this exact game state, though: a different save needs
new scripts.

## Recordings

Without the ROM the same tests replay recordings of the two sessions,
`emerald_{trade,battle}_p{0,1}.linktrace.gz`, one per player. They
were made with the runner's `--capture` over the IPC link, from the
ROM, save and scripts above:

    emerald_link_runner --mode ipc --rom <Emerald> \
        --sav0 emerald.sav --sav1 emerald.sav \
        --script0 emerald_trade_p0.script --script1 emerald_trade_p1.script \
        --dump <dir> --speed 0 --timeout 2000 --capture emerald_trade

They hold no ROM data: only the game's writes to the link registers
(SIOCNT, SIODATA8, RCNT) and what every transfer delivered
(SIOMULTI0-3), each timed in CPU cycles from the event before, and
the two points where the players meet (the start of the session, the
end of the script). The trade has 36622 transfers, the battle 26010.

`--replay <prefix>` plays them back without a ROM: each side makes the
recorded writes at the recorded times, counted from the previous one
or from the transfer before, and every transfer has to deliver the
recorded data. The master's open-loop timing only holds within a link
session: before it starts one it waits until the slave has made its
own setup writes for it (the slave reports its progress through the
runners' pipe), as the game's handshake does when it is played.

`--session-transfers <n>` keeps only the first n transfers of each
session, for slow links: `link.emerald.<scenario>.socket.latency`
replays over a link 50 ms each way with 20.

A different save or new scripts need new recordings: capture both
scenarios again and replace the four files.

The wireless scenarios have no recordings: the adapter's emulation
answers by wall-clock time and by when the partner's data arrived, so
the same session does not give the same answers twice, and a recording
cannot be replayed word for word as the cable's is. Without the ROM they
do not run. Nor do they run over a link with an Internet's latency: at
20 ms each way the game gets as far as "Is this trade okay?" and then
reports a communication error.
