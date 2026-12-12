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

- **trade** (`emerald_trade_p0/p1.script`): both enter the Trade Center
  and take the seats; player 1 offers its Treecko, player 2 its Kirlia.
  Each side checks the nickname that arrived in its party, then both
  cancel out of the trade screen and return to the room.
- **battle** (`emerald_battle_p0/p1.script`): both enter the Colosseum
  for a single battle and stand on the markers. Player 2 fights one
  turn, then picks RUN, which forfeits a link battle. Each side checks
  `gBattleOutcome` (won / lost), and both return to the room.

Each scenario runs over the IPC link and the socket link
(`link.emerald.<scenario>.<ipc|socket>`). The scripts navigate by the
game's own state (map, player position, menu cursors and callbacks in
RAM; the addresses are in the scripts' comments and the runner's
`--player-obj`, `--player-avatar` and `--link-objs` defaults), not by
frame counts, so they tolerate timing differences between the links.
They depend on this exact game state, though: a different save needs
new scripts.
