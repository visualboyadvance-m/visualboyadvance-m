# Crystal link-test fixtures

`crystal_cyndaquil.sav` and `crystal_totodile.sav` are the battery saves
`gb_link_runner` boots players 0 and 1 from in the `link.crystal.*` tests.
The ROM itself is commercial and is never bundled: the tests take the path
of a US Pokémon Crystal 1.1 (SHA-1 f2f52230b536214ef7c9924f483392993e226cfb)
from the `VBAM_TEST_CRYSTAL_ROM` cache variable. The RAM addresses in the
scripts are that version's, as the pokecrystal disassembly's
`pokecrystal11.sym` names them.

## Provenance

Both saves were made for these tests, from a new game played under the
runner with no save and no link: `crystal_newgame.script` (its header
says how to run it). The intro takes the defaults: a boy, the clock left
at 10:00 on a Sunday, the player named CHRIS (the first name the game
offers), no nicknames, the rival named SILVER. The game is played to the
point where the Cable Club opens -- the Mystery Egg handed to Professor
Elm -- then on to the first Pokémon Center, Cherrygrove's, where the
player is healed, goes up to the second floor and saves at (4,4), facing
up between the Trade and Colosseum receptionists. The two saves differ
only in the starter: a level-6 Cyndaquil (`crystal_cyndaquil.sav`) and a
level-6 Totodile (`crystal_totodile.sav`). Both trainers are CHRIS with
the ID 42049; Crystal does not mind trading between equal IDs.

They hold no personal data: the names are the game's defaults, and the
cartridge clock was set by the runner. Each file is 32816 bytes: the
cartridge's 32 KB of battery RAM and the 48-byte clock record VBA-M
appends for MBC3 carts. They are loaded read-only: the runner never
writes them back (`savewrite` goes to the dump directory), and it starts
the cartridge clock from the current time at the time the save holds, so
the game never finds it run down.

## Scenarios

`crystal_club.script` is the shared start: CONTINUE, and check that the
player stands where the save left them. From there:

- **trade** (`crystal_trade_p0/p1.script`): both talk to the Trade
  receptionist, save, enter the Trade Center and sit at the table (the
  side depends on which game ended up the link's clock master:
  `crystal_seat_{left,right}.script`). Each offers its starter; each
  checks that its party is now the other's Pokémon -- species and
  nickname -- then both cancel out of the trade screen and leave the room
  (`crystal_exit_{left,right}.script`), which closes the link.
- **battle** (`crystal_battle_p0/p1.script`): the same at the Colosseum
  receptionist. Each side checks the foe's species once the battle is on,
  both use their first move for one turn and check the move the other
  side used (TACKLE, SCRATCH), then player 0 runs, which forfeits a link
  battle. Each side checks `wBattleResult` (player 0 lost, player 1 won),
  and both leave the room.

Both players talk to the receptionist on the same frame. In her "Please
wait" each game listens with the external clock for three frames, then
alternates every frame between clocking a byte out and listening;
whichever is heard first becomes the slave. Started together both can
clock at once, and the link has to give two clock masters nothing, as a
real cable does. Before the link told a request from a reply (each
transfer is now a frame with its kind and a sequence number), it handed
each the other's byte: both games then took the slave's part and waited
for each other, so player 1 used to start 40 frames late.

In the trade, player 1 stalls for 1.5 s in the Trade Center, as a window
that loses focus with pause-when-inactive would, and the link has to
carry the session over it.

Each scenario runs on the IPC link and the socket link
(`link.crystal.<scenario>.<ipc|socket>`), paced at 3x real time: the
Game Boy link keeps no clock of its own, so the two games keep in step
by the wall clock, as two GUI instances do.

The scripts navigate by the game's own state (map, position, battle mode,
the script engine's running flag; the addresses are in the scripts'
comments). Screens that come up only once both games have exchanged data
-- the trade screen, after the parties are exchanged and again after the
trade; the battle menu, after each turn -- are waited for in the
tilemap (`c4a0`): the trade screen's CANCEL row and the battle menu's
FIGHT row. Those waits last as long as the slower game takes, so a fixed
frame count there failed when one game ran slower than the other (under
load, on a busy test machine). Only short pauses inside one game's own
screens are frame counts. The scripts depend on this exact game state:
different saves need new scripts.

## Recordings

Without the ROM the same tests replay recordings of the two sessions,
`crystal_{trade,battle}_p{0,1}.linktrace.gz`, one per player. They were
made with the runner's `--capture` over the IPC link, from the ROM, saves
and scripts above:

    gb_link_runner --mode ipc --rom <Crystal> \
        --sav0 crystal_cyndaquil.sav --sav1 crystal_totodile.sav \
        --script0 crystal_trade_p0.script --script1 crystal_trade_p1.script \
        --dump <dir> --timeout 2000 --capture crystal_trade

A Game Boy's link sees nothing but bytes: the game hands it the byte to
send when it starts a transfer and takes the byte that comes back. So the
recordings hold each byte a player clocked out (X) or had clocked in by
the other (R), with the byte sent and the byte received, plus the points
where the players meet. That is the save data the games exchange (the
parties, the trainer names, the battle's random numbers and moves), and
no ROM data (the only runs of bytes also found in the ROM are the name
CHRIS and its padding). The trade has 2407 bytes, the battle 829. Which
player is the clock master is the games' choice: player 1 in the trade,
player 0 in the battle. Only the last two bytes, as the games close the
link on the way out of the room, are clocked by both at once, and both
sides read 0xff for them, as two clocking consoles do on the link.

`--replay <prefix>` plays them back without a ROM: each side clocks its
recorded bytes out through `gbStartLink` and polls `gbLinkUpdate` for the
ones the other clocks, as the core does, and every byte has to come back
as recorded on both sides. `--session-bytes <n>` keeps the first n, for
slow links: `link.crystal.<scenario>.socket.latency` replays 20 over a
socket link 50 ms each way.

A different save or new scripts need new recordings: capture both
scenarios again and replace the four files.
