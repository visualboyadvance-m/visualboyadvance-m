# Final Fantasy Tactics Advance link fixtures

`ffta_p0.sav` and `ffta_p1.sav` are battery saves of Final Fantasy
Tactics Advance (US, AFXE) for link tests: each game has just reached the
point where the game allows linking, with the Link command in the world
map's START menu. The ROM itself is commercial and is never bundled.

## Provenance

Both saves were made for these tests, from a new game, under the runner:

    emerald_link_runner --mode ipc --link none --no-rtc --flash-size 0x10000 \
        --rom <FFTA> --sav0 none --sav1 none \
        --script0 ffta_newgame_p0.script --script1 ffta_newgame_p1.script \
        --dump <dir> --speed 0 --watchdog 7200

and are the batteries the games hold at the end (`<dir>/p0_link.sav`,
`<dir>/p1_link.sav`). The run is 348109 frames a player, about 7 minutes
on a desktop (both players run at once). Nothing is linked yet, so the
input gives the same game on every run: the command above reproduces both
files exactly.

Player 0's Marche is named Test and leads clan Alpha; player 1's is Peer,
of clan Kappa, so each game shows the other's clan when they link. The
saves hold nothing else of anyone's: the names, the default options, and
the game after its first three missions. Each is 65536 bytes, the game's
512 Kbit flash, with the game in file 1 (bytes 0x4000-0x7FFF); the rest
is erased. The two differ only in 16 bytes: the letters of the names
that differ, each name kept in two places, and the 4 bytes at 0x700C,
which change with them (likely a checksum).

What the game writes there is its own: about 240 bytes of it are 4bpp
tiles also found in the ROM (a few letters with an underline at
0x4CB0-0x4D2F, ROM 0x3D5994, and part of an image at 0x4F30-0x4F9F, ROM
0x3BE6B4), copied into the save block by the game; they were left as the
game saved them, since editing the save would make it no longer the
game's.

## The playthrough

`ffta_newgame_p{0,1}.script` hold the names and include three shared
parts:

- `ffta_newgame_title.script`: the title, NEW GAME, the opening, to
  Marche's name entry;
- `ffta_newgame_story.script`: the snowball fight, the move to Ivalice,
  the first battle (Marche and Montblanc against two enemies), to the
  clan name entry;
- `ffta_newgame_missions.script`: Sprohm placed on the world map; at the
  Sprohm pub, mission 001 Herb Picking (Giza Plains) taken and won, the
  Lutia Pass it rewards placed; 002 Thesis Hunt (Lutia Pass) taken and
  won, Nubswood placed; 003 The Cheetahs (Nubswood, with Ritz and Shara as
  guests) taken and won, Eluut Sands placed; the scene that follows in the
  Sprohm pub, the pub's "!Linking" rumor read (reading it is what turns
  the Link command on), and the game saved to file 1 from System > Save.

The battles were played, not skipped: every turn was a move and a Fight
(or a Potion, or Wait) chosen from the units' positions and HP, and the
scripts keep exactly the inputs that were played. Nothing writes the
game's memory; the scripts only read it (`waitmem`, `mashmem`, `expect`).
The title and story parts wait on the game's state where it matters; the
mission part was recorded from an interactive session (the runner's
`--script0 -` mode, driven by a program that read the battle state with
`peek`), so it is frame-counted. Each turn was tried from a saved game
with a few frames' delay first, and the best was kept; the kept inputs
alone, from power-on, reach the fixture, which is what the command above
checks (it ends with `expect`s on the two names and the clan's funds,
read back from the game's own copies).

The session ran on Linux, where the runner's `savestate`/`loadstate` keep
a game as a stopped `fork()` of the process. A save state file was not
enough then: the core did not save its event scheduler, its absolute cycle
counters, the prefetch, timer and DMA counters, or the sound FIFOs' split
between ring and playing word, so a game loaded from a save state ran a
few cycles differently from the same game played straight through. In
FFTA the random number state soon differed, and a battle that was won
from a loaded state was lost when the same inputs were played from
power-on. States from version 13 on (14 on the Game Boy) hold all of
that, and `frame_dump --state-check` checks that a loaded state replays
frame for frame (the `gba.savestate.replay` and `gb.savestate.replay.*`
tests). The recording replays the same on Windows (MSVC) and Linux
(GCC) builds.

Both players' name inputs take the same number of frames (the shorter
ones are padded with LEFT/RIGHT pairs). That is not enough on its own:
typing the clan's name draws from the game's random number generator
(`NextRandom15()`, an LCG whose state is at 0x030034B0, decomp), and how
many times depends on the letters. With "Ember" player 1 drew once more
than "Alpha" did, lost a battle that player 0 won and ended on the title
screen; "Kappa" draws as many times as "Alpha" (so do Dance, Bacon,
Karma, Noble and Umber), and from there the two games stay in step:
player 1 wins the same battles in the same turns.

## Addresses

Names marked "decomp" are from the Final Fantasy Tactics Advance
decompilation, <https://github.com/ffta-decomp/fftadecomp> (CC BY), file
`config/symbols.ld` or `reconstruction/symbols.json`; the rest were found
with the runner (memory dumps before and after an input).

| Address | What | Source |
| --- | --- | --- |
| 0x020166EE | name entry buffer (two bytes a letter, `40 73` after the last) | runner |
| 0x02001F1C | Marche's name as the game keeps it (`PrimaryLiveName`) | decomp |
| 0x02001F64 | the clan's funds, a 32-bit word ("the money word", `reconstruction/src/engine/08054e14.c`) | decomp |
| 0x020021A0 | the clan's name (`SecondaryLiveName`) | decomp |
| 0x0200F390 | scene/battle runtime block (`gSceneRuntimeBase`) | decomp |
| 0x0200F3B0 | in it, the battle input mode: 04 a unit's command menu, 01 the map cursor (move or target), 00 neither | runner |
| 0x0200F3B8 / 0x0200F3BC | the battle map cursor's x / y | runner |
| 0x02002FC4 | `gUnitPoolA`, 264-byte unit records: enemies and guests in battle (HP at +0x18, map x/y at +0xF6/+0xF7) | decomp |
| 0x02000080 | `gUnitPoolB`, the clan's units, same layout | decomp |
| 0x02030F9C | pointer to the unit whose turn it is | runner |
| 0x0202DDD9 | the command menu's cursor (0 Move, 1 Action, 2 Wait, 3 Status) | runner |
| 0x030034B0 | random number state (`NextRandom15`, `SeedRandom`, `src/engine/math/08002804.c`) | decomp |
| 0x02002C16 / 0x02002C18 | world map cursor (or the symbol being placed) x / y | runner |
| 0x02029620 | 03 while the pub's list of link missions is open | runner |
| 0x02029621 | that list's cursor | runner |
| 0x02030F8C | before a battle: 00 its notices, 02 the unit roster, 05 a unit being placed | runner |
| 0x0201F174 | in a link battle, the other player's units, same layout as `gUnitPoolB` | runner |

Letters in the names are two bytes, 0x80 and a code: A-Z are 0xB0-0xC9,
a-z 0xCA-0xE3.

## Linking

After the rumor, the world map's START menu reads Party, Clan, Link,
Area List, System. Link takes the game to the pub, where the master
explains linking (and that the game is saved when it links) and offers:

- **Team Up**: link missions fought together (co-operative bosses,
  races for the most KOs; more after the story);
- **Trade Items**: equipment, mission items or law cards, for 5000 gil
  from each clan (these saves have 12520);
- **Trade Units**: a generic clanner for one of the other player's;
- **Leave**.

`ffta_link_menu.script` loads file 1 on both GBAs and has each choose
Link, to the pub's link menu; `ffta_link_trade.script` goes on to Trade
Items:

    emerald_link_runner --mode ipc|socket --link cable --no-rtc \
        --rom <FFTA> --sav0 ffta_p0.sav --sav1 ffta_p1.sav \
        --script0 ffta_link_trade.script --script1 ffta_link_trade.script \
        --dump <dir> --speed 0

The master says "Hang on, I'll see if I can find a clan to trade with
you." with the Access lamp lit, and once the games have found each
other, "A new clan! Clan Kappa will trade with you." on player 0 and
"Clan Alpha" on player 1, about 4 seconds after both asked. That works
over IPC and over the socket link, at any speed. FFTA uses the cable
only: it has no Wireless Adapter support.

## The trade

`ffta_trade_p{0,1}.script` go on from there and trade player 0's Wizard
Hat for player 1's Chain Plate:

    emerald_link_runner --mode ipc|socket --link cable --no-rtc \
        --rom <FFTA> --sav0 ffta_p0.sav --sav1 ffta_p1.sav \
        --script0 ffta_trade_p0.script --script1 ffta_trade_p1.script \
        --dump <dir> --speed 0

Each takes the two messages that follow "A new clan!" and opens the list
of what it can trade (Equipped, the first page, then a page per kind;
the list takes over 200 frames to open), picks its item and confirms
"Trade <item>? Yes" (`ffta_trade_end_p{0,1}.script`), which takes the
5000 gil fee: the scripts wait for the funds to read 7520 (`60 1D 00 00`
at 0x02001F64). Each then presses A until the item it gets is in its
inventory: the Wizard Hat's count at 0x0200196E on player 1, the Chain
Plate's at 0x02001956 on player 0 (each 01 before, 02 after; the given
item's count drops to 00). An item worn by a unit cannot be traded: the
list greys it out ("2/2", both worn), so the two items are ones nobody
wears ("0/1"). Player 1 goes RIGHT, DOWN, DOWN to its armor page's
Chain Plate; player 0 goes RIGHT and LEFT back to its first page's
Wizard Hat with a pause, so that the two take the same time.

The two scripts meet once the games have found each other (`waitpeer
run`). A game that stops there while the other is late stops answering
the link, and the other game, waiting in a transfer, never comes: with
`run` each game runs on while it waits, as a player's would. A recording
leaves such a meeting out, since the transfers keep a replay in step.

The ctest entries `link.ffta.trade.{ipc,socket}` play it when
`TEST_FFTA_ROM` is set and otherwise replay the recording
`ffta_trade_p{0,1}.linktrace.gz` (made with `--capture ffta_trade` from
the IPC run above; about 25400 transfers); `.socket.latency` and
`.socket.internet` replay its first 400 over a link 50 ms each way and
the simulated Internet link.

## The battle

`ffta_battle_p{0,1}.script` take Team Up instead, from the same saves:

    emerald_link_runner --mode ipc|socket|buttons --link cable --no-rtc \
        --rom <FFTA> --sav0 ffta_p0.sav --sav1 ffta_p1.sav \
        --script0 ffta_battle_p0.script --script1 ffta_battle_p1.script \
        --dump <dir> --speed 0

Once the games have found each other, player 0's pubmaster offers the
link missions this far into the game, Pam Le Fey and Newbie Hunt, and
player 0 picks Newbie Hunt (rank 3, Nubswood: "Defeat all enemies to win.
Compete with your support clan to see who can defeat the most enemies!").
Player 1 is told it will help clan Alpha, waits for the mission, and
accepts it ("Accept these conditions? Yes"); the two games then load the
same battle: eight monsters, goblins most of them, against both clans.

Each player sends two units from the roster, Marche and Montblanc, onto
the tiles its cursor starts on (`ffta_battle_deploy.script`), and starts
the battle. A game opens a unit's command menu only for its own units;
the other player's turns, and the goblins', arrive over the link. Each of
the four units takes Wait on its first turn (`ffta_battle_turn.script`):
nothing in the scripts depends on what the goblins do, or on how long the
link takes, only on the game's state. In this battle the turns go Alpha's
Marche, Kappa's Marche, Alpha's Montblanc, Kappa's Montblanc, the goblins'
in between; the next unit to move is Alpha's Marche again, and that turn
waits for player 0, so both games stop at the same point of the battle
however far apart they run. There the two compare what they hold
(`ffta_battle_compare_p{0,1}.script`, the runner's `expectpeer`): every
byte of the enemies' records (`gUnitPoolA`), and each clan's two units.
A game keeps its own clan's units in `gUnitPoolB` and the other player's
at 0x0201F174, in the same layout; the records agree but for bytes 0-2
and 0xF9 on, which say whose the unit is, so bytes 0x03-0xF8 are
compared.

The ctest entries `link.ffta.battle.{ipc,socket,buttons}` play it when
`TEST_FFTA_ROM` is set, about 17000 frames a player. The battle has no
recording: its ~186000 transfers would make one of 2 MB.
