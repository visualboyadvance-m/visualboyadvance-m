# Rollback link

A third way to run the network link, next to the "link protocol" mode and
button press mode (`doc/link-protocol.md`).

## Why

In the "link protocol" mode every transfer the games make waits for the
other side: a GBA cable transfer costs the master a round trip, so a
game that makes one a frame runs at about 1000 / round trip (ms) frames
a second -- Pokémon Emerald's cable trade runs at about 6 fps over a
22 ms round trip, and Final Fantasy Tactics Advance's link battle,
~186000 transfers, takes over two hours. Button press mode runs both
games on the server instead, which needs only the buttons to cross, but
the client's player then sees and hears the game a round trip late.

The targets: 60 fps at 40 ms one way, at most a drop to 55 fps beyond
that, and no waits between any two points on broadband. Each player's
emulator runs only its own console, its own game and its own save; only
the link crosses the network (running both consoles on each machine is
out, see the project notes).

## The idea

A real cable is a shared clock: a transfer happens at one instant for
all the consoles, and what each one latches is the others' registers at
that instant. Each side can therefore run ahead on a guess of what the
other's registers hold, and fix the guess when the truth arrives:

1. Both sides count the session's emulated time, in 16.78 MHz cycles
   (the Game Boy's x 4, or x 2 at double speed) from the start of the session,
   which begins at a frame boundary on both.
2. Each side sends what its console does that the other can see, as
   events stamped with that time: for the GBA multiplayer cable, the
   master's transfer starts (time, baud rate, its word) and every
   side's changes to its outgoing word (SIOMLT_SEND, and whether its
   port is in multiplayer mode at all).
3. Each side emulates without waiting. Where it needs the other side's
   registers at a time it has not heard about yet, it predicts them:
   at first, as they last were (a client predicts that the master
   starts no transfer). It keeps a snapshot of its emulator at every
   frame boundary, and the inputs of every frame, for the last few
   frames.
4. When an event arrives that contradicts what was used -- the master
   started a transfer the client did not run, or a client's word at a
   transfer's time was not the one the master latched -- the side
   restores the snapshot of the frame the event falls in and runs the
   frames since again, with the event, its own recorded inputs, and its
   output muted, up to the present. The game then holds exactly the
   history a cable would have given it.
5. A side that rolls back may now do differently after the event's time
   (another word, a transfer at another time): it sends, for that time
   on, a correction: "my events from time t are these", which replace
   the ones it sent before. The other side treats them as any event.

This is optimistic distributed simulation ("Time Warp", Jefferson,
1985) with two to five processes. It converges because nothing a
console does is seen by the others sooner than its own effect on the
link: a word latched at a transfer's start reaches the games at its
end, a transfer length later.

### How far back

A side may have to go back to the earliest time it may still be told
about: the other side's own time when it last reported, or the time of
an event of this side's that the other side has not yet confirmed
having taken, whichever is earlier. Snapshots older than that are
dropped. When that time is more than the window (`W` frames, chosen
from the round trip, at most about 20) behind, the side waits: the
link is then as slow as today's, but no slower.

Both sides also keep their clocks together: each reports its emulated
time, and the one that is ahead by more than the latency would explain
slows by a frame now and then, as GGPO does, so that neither keeps
rolling the other back.

### What must replay exactly

A rollback runs frames again, and they must come out the same as they
would have the first time, but for the corrected events:

- The save states must hold the whole emulator. They do now (state
  versions 13 and 14 have the timing blocks; `frame_dump --state-check`
  and the `state.*` tests check that a loaded state replays frame for
  frame), but the memory states are gzip streams, too slow for a
  snapshot every frame: the rollback snapshots are raw.
- The buttons of every frame are recorded and given again.
- The real-time clock (Pokémon Emerald's) reads the wall time once a
  frame, recorded with the frame.
- The link's own state (the session time, a transfer in progress) goes
  in the snapshot with the emulator's.
- Nothing leaves while frames run again: no picture, no sound, no
  battery file. The battery is written only from frames no rollback
  can reach any more, so a guess never reaches the disk.

### What it cannot do

A rollback fixes a wrong guess, but cannot make the truth arrive
sooner. When a game's next word depends on the word it just received,
and the words cannot be guessed, the correct history advances by one
transfer per one-way latency, and the window then fills and the link
waits -- still twice as fast as today's round trip per transfer, but
not 60 fps. How often guesses are right decides it. On the recorded
link traces (`src/core/test/*.linktrace.gz`), guessing "the same as the
last word from that player", or the best of the words up to 32
transfers back:

| Session            | Words guessed right | Frames with a wrong guess |
|--------------------|---------------------|---------------------------|
| Emerald trade      | 97.5%               | 6.5%                      |
| Emerald battle     | 92-93%              | 17%                       |
| FFTA (trade)       | 75%                 | 97%                       |

Emerald's link then holds 60 fps over continental distances; FFTA's
packets need better guesses ("Guessing").

## The three links

The rollback link runs all that the network link does:

| Link                | Players | Code (`src/core/gba/`)    |
|---------------------|---------|---------------------------|
| GBA cable           | 2 to 4  | `linkRollbackCable.cpp`   |
| Game Boy cable      | 2       | `linkRollbackGB.cpp`      |
| Four Player Adapter | 3 or 4  | `linkRollbackGB4.cpp`     |
| Wireless Adapter    | 2 to 4  | `linkRollbackRfu.cpp`     |

`SetLinkRollback()` on the server turns it on, which the wx and Qt ports'
Start Network Link dialogs do in their "Rollback" mode
(`GBA/LinkRollback`, off by default). `linkRollback.cpp` has what the
three share: the connections, the snapshots (`core/base/rollback.h`),
going back, waiting for a side too far behind, and keeping the clocks
together. Its two messages are the first two of the table:

| Type | From   | Fields                                   | Meaning                               |
|------|--------|------------------------------------------|---------------------------------------|
| H    | all    | now, final time, wall ms, echo, held     | every frame: where it is              |
| G    | all    |                                          | goodbye                               |

With more than two players the clients are connected to the server only,
which passes on what the others must hear.

## Guessing

`internal/linkGuess.h` guesses the other side's words for both cables,
knowing nothing of the game. Two guessers run beside each other, and
whichever was right more where the two differed, in that place of a
packet, is taken; the simple one at first.

A burst is the transfers less than a quarter of a frame apart, a game's
packet, and the place is the transfer's number in it. The places differ:
in Pokémon the first word is a checksum of both sides' words in the last
packet, the same on both sides, which only "this side's own word"
guesses, and the rest are each side's own. It matters more than its share
of the words: a game that reads a checksum that does not fit what it has
takes the link for broken and starts no more transfers, so nothing goes to
the slave ahead of time and the session moves a frame a round trip.

The simple guesser takes what came before after the same words, or else
the best lately of four rules: the other's last word, this side's word in
this transfer or in the one before, and the other's word in the same
place of the burst before. The other one is a vote of some thirty ways to
guess: this side's last words, the other's last words and those of the
same place up to four bursts ago, counters going on, sums of the last
packet, a pattern that has come before, and tables of what followed the
same words; each weighs as much as it has been right in this place, with
the newest words of the other side guesses themselves, as in play.

The other side's answer to the same transfer in another history (a hint)
is taken where hints have done better than the guess they contradicted: a
true checksum with the last packet still guessed is the mismatch above.
All of it learns from the transfers as they become final, not from every
answer: an answer to a history with a wrong guess in it taught that
history's words.

`link_guess_tests` runs the guesser over the recorded sessions with the
answers a few frames late and holds it near these (percent of the words
guessed wrong; in brackets, by the simple guesser alone):

| Session        | 3 frames late | 8 frames late |
|----------------|---------------|---------------|
| Emerald trade  | 1.4 (1.5)     | 1.7 (1.7)     |
| Emerald battle | 4.7 (6.9)     | 5.4 (7.2)     |
| Advance Wars   | 7.9 (11.1)    | 10.8 (23.3)   |
| FFTA trade     | 23.3 (28.5)   | 23.7 (28.3)   |

What is left is mostly the other side starting on something new, which
nothing before it tells.

## The Game Boy's cable and adapter, and the Wireless Adapter

These have no master whose history is the session's, and share an
engine (`linkRollbackLog.cpp`). Each side keeps a log of what its console
did that the others can see, stamped with the session's time, and sends
what it adds; a side that goes back and does differently sends the
differences. All the logs together are the history, and every side works
the same out of them.

| Type | From   | Fields                                   | Meaning                               |
|------|--------|------------------------------------------|---------------------------------------|
| E    | all    | player, time, size, the entry            | an entry of its log                   |
| D    | all    | player, time                             | there is no entry then any more       |
| S    | all    | player, time, four counts                | every frame: its log is firm that far, and how many of each player's changes it has taken in |

A log is firm up to its side's present, or to its oldest guess that has
not been confirmed, as that may yet change what it did. It is final as
far as it is firm and has taken in the others' changes. A guess that was
right counts as open again once the other's log no longer agrees with it:
the other side cannot tell, and would take that time for final.

What a side says is firm holds for the others' logs as it has them, so
whatever it worked out from them must come out the same when its frames
run again, unless one of those logs changed. The Game Boy's cable goes by
the furthest the other side ever said its log was firm for that, not by
what is known of it, which is less while the other side has yet to take
in this one's last changes. An entry that comes for a time already taken
for final ends the link: the games would go on with different data
otherwise, and nobody be told.

**Game Boy.** An entry is the serial port's state: armed on the external
clock and with what byte, or a transfer it clocks and how long that takes.
Both sides work out from the two logs what becomes of a transfer. One that
meets a listener brings each the other's byte; the clocking side guesses
the listener's where its log is not known that far.

A transfer that meets nobody goes on for up to two frames while the other
game listens on and off. It is known to go on as far as the other's log
is known, and is firm that far: two sides that both clocked at about the
same time, each firm only up to its own transfer's end, waited for each
other for good.

A game that waits at a link club listens for a moment, then clocks a
transfer, over and over, and two games meet where one clocks as the other
listens. Two Game Boys drift into that; two emulated ones run at one rate
and might never. So a transfer that meets nobody, started where the other
side was listening a short while before, goes on for up to two frames
until it does; where both clock at once, player 1's goes on.

**Four Player Adapter.** Three or four Game Boys are on one of these
(DMG-07), which clocks them all, at a pace the games set; none of them
clocks anything. Each side runs an adapter of its own
(`internal/gbFourPlayer.h`) from the session's start, by the session's
time, so all are at the same byte at the same time. The one thing they
need from each other is what each game replied to a packet, up to four
bytes and whether it asked for the pings again. An entry is that, at the
time the packet ended, where it differs from the entry before.

The replies are needed as the next packet begins. A side takes the last
entry it has of each player's then, so one that has not come is guessed to
be the same as before, and a side goes back to that packet's first byte
when an entry comes that makes it another. F-1 Race sends the state of a
car in each packet, 40 a second, and mostly the same as before.

**Wireless Adapter.** Every 3,000 cycles, as over the network link, a side
adds an entry with what its adapter has for the others, if there is any:
what they see of it (hosting, the room asked for, its clients, the room's
name) and the data its game sent. An adapter takes a while to bring
something to another, and the games make do with that. So an entry says
when it is due, as long after it as the way to the others takes and two
and a half frames (from 2 frames to 12), and nothing is guessed: a side
goes back only for what came later than that.

## The GBA's cable

After the ready packet, each message on the connection is a type byte and
little-endian fields:

| Type | From   | Fields                                   | Meaning                               |
|------|--------|------------------------------------------|---------------------------------------|
| T    | master | index, start time, word, speed           | it started transfer `index`           |
| N    | master | index, start time, word (32 bits), mode  | it started normal mode transfer `index` |
| X    | master | index                                    | transfers from `index` on are void    |
| R    | slave  | index, its word, key, start time         | its word in transfer `index`          |
| W    | master | index, three words                       | the slaves' words it completed it with |
| P    | all    | player, time, RCNT                               | its game wrote RCNT then (see below)  |
| Q    | all    | player, time                             | the P's for that time and later are void |

A byte that is no type, or a message for another player than the one it
came to, is passed over.

The key is a hash of every transfer before `index` (start time, master's
word) and of `index`'s start time, so a master takes a reply only for
the history it has; a reply for another one (a transfer the master since
voided) is ignored. The master's word in `index` is not in it: the slave
latches its own word at the same instant, so a master that went back and
starts the transfer again at the same time with another word keeps the
answer it had (this took the 40 ms trade's waits from 25 s to 18, and
its lowest 5 s from 21-26 frames a second to 36-44).

The master starts a transfer at the next multiple of 1,024 ticks (61 us)
after the game asks for it. A game's code gets to its next transfer a
few cycles sooner or later depending on what the last one brought, so
after a wrong guess every later transfer moved by a few ticks when run
again (5,200 of the 5,700 changes in a battle were of the start time
alone, 90% of them by under 256 ticks), and each move made it another
transfer to the slave, to be answered again. Both sides have the
transfer at the grid's time, so to the games the master asked that much
later. Emerald, FFTA and Advance Wars run the same with a grid up to
8,192 and fail to link from 16,384 (`link.advancewars.versus.rollback`
and `link.ffta.trade.rollback` are there for it).

The master completes a transfer with the replies that are there, and with
a guess for a slave whose reply is not. With two or three slaves it tells
them the words it completed each transfer with (W), and they take the
others' from there; a slave's own word is always its own.

In normal mode the word goes one way (`doc/link-protocol.md`, "Normal
mode"), so such a transfer needs no answer and no guess. It is one of
the same history, with the next index, and starts when the game asks for
it, not on the grid: a game sends thousands of them back to back. The
master ends its side by its own clock, as without a cable. A slave that
is told of one too late goes back to its start, as for any other.

A wrong guess rolls the master back to the transfer's end. A side that
goes back sends what each frame has for the other as it runs it again,
not after the last: with 15 frames to run again the other side waited 15
to 20 ms for words it had after the first, on every turn of an exchange.
A frontend that paces its frames can give the link the time between them
(`LinkRollbackIdle()`), which takes what arrives then at once.

A side stops to wait when its present is more than the window ahead of
the history both sides agree on: (round trip x 4 + 60 ms) in frames,
from 10 to 56 (the history keeps 72). The heartbeats give the round trip
and how far apart the two clocks are; a side more than 1.5 frames behind
the other's last word (plus half the round trip) runs a frame more, one
in 8 (in 2 when 6 behind), silently: it shows and plays nothing
(`Emulator::emuSilent`), so it takes no time a frontend's pacing, by the
clock or by the sound, would make up, as it does a frame the side ahead
lets go. Time the sound driver keeps a frame waiting for room, which is
how the wx and Qt ports pace theirs, counts as the host's
(`Emulator::emuSoundWaitMs`). Only a side whose host waits 5 ms or more on average between a
frame call's return and the next does: one run flat out has no time to
spare (the spacing of the calls themselves would count its waits for the
other side, and took one for paced).

Measured, with `emerald_link_runner --mode rollback --speed 1`
(`VBAM_ROLLBACK_TRACE=1` traces it, `2` lists the transfers as they
become final, the same on both sides, `3` prints a status every 2 s and
why each wait, `4` each wrong guess):

- Emerald battle, one host, 40 ms each way (round trip 96 ms): passes;
  6 minutes, 19,000 frames, 70 s of it waiting (19%), 3,720 of 58,793
  transfers guessed wrong; the lowest 5 s about 12 frames a second.
  The master spent most of its waits 15 frames ahead of the slave: the
  test's pacing made up the frames it let go. With the catch-up frames
  the trade at 40 ms waits 25 s in 342 (7%), the lowest 5 s 21-26 frames
  a second, and of the master's waits 92% are for replies to the
  history before a wrong guess.
- Emerald trade and battle, this host and a Mac over a simulated Mumbai
  link (dummynet and netem: 100-120 ms each way, 20 ms of jitter, 1%
  loss; the round trip under load 300-600 ms): the link holds (both
  sides' final transfers agree, every run), and the four rollback tests
  passed 7 of 8 times over two runs; the eighth, the trade with 40 ms
  more each way, fell under the test's floor of 1 frame a second for 5
  s. The trade passes in under 5 minutes, where over the link protocol
  it does not finish in 30, but slowly: about 16 frames a second on
  average without the 40 ms, 31 with them (the paced side waits less),
  and at times 1-2.

  Getting the tests there took making `emerald_link_runner` judge every
  step by the history both sides confirm, not by the newest frame, which
  is a guess up to 56 frames ahead (the 1 of 4 trades `1d8c224d`'s
  message has as 5 of 6 had 4 of its runs on ports outside the simulated
  link): `SetLinkRollbackFrameHook()` sees each frame as it is run, run
  again included, and `LinkRollbackStats::final_frames` says which runs
  are final. `waitmem`, `mashmem` and `tapmem` succeed on a final frame
  that matched, so they also see states that last a few frames (the
  battle's move menu), and tap again only once the confirmed history
  shows whether the last tap took (taps on the newest frame took twice
  and carried a menu's cursor past its place). Walks read the player's
  position in the confirmed history and tap each step for under a
  step's 16 frames: in the link rooms a player's own step shows in the
  newest frame only a round trip on, and holding the key until then
  walked several tiles, back down onto the exit, whose "The link will be
  terminated" question then took every key. The trade menu's steps are
  checked (`rollback mashmem ...`, as the wireless adapter's trade has
  the heap elsewhere).

- With the grid, the places, the hints, the learning from the final
  history and the frames' words sent as they are run again (and the
  window at 4 round trips, which before those only ran further on wrong
  guesses): Emerald at 40 ms each way, battle 59.7 frames a second on
  average with 1.9-2.6 s of waits in 2 minutes and the lowest 5 s at
  47-50 (from 53, 31 s and 24-29), trade 59.4 with 2-2.6 s and 43-46
  (from 56, 14 s and 32-33). Over the simulated Mumbai link the paced
  sides run at 42 frames a second in the trade and 30 in the battle
  (40 and 23), the lowest 5 s at 1-6, and the set with Advance Wars and
  FFTA's trade takes 934 s.

- With the fixes below as well (the pins, the frame before a corrected
  transfer, the clocks), in real time on one host, each session in a
  network namespace whose loopback netem delays, average frames a second
  of the two players:

  | Session             | 45 ms ± 4, 0.3% loss | 100 ms ± 8, 1% loss |
  |---------------------|----------------------|---------------------|
  | Emerald trade       | 58.9, 59.1           | 56.0, 55.8          |
  | Emerald battle      | 59.3, 59.3           | 53.0, 52.5          |
  | Advance Wars versus | 58.6, 60.0           | 59.0, 60.0          |
  | FFTA trade          | 60.0, 60.0           | 58.3, 57.9          |

  The battle at 100 ms is the one below the target of 55, with about 20 s
  of waits in 2 minutes and its lowest 5 s at 15 to 30. The window and
  the slave's trailing do not change that: 3 round trips instead of 4
  gave the same average, 5 and 7 (with a history to match) 45 to 52, and
  a slave level with the master, half way or trailing in full 51 to 54,
  which is what one run differs from the next.

What is left of the waits is the games' own exchanges, where one side's
packet answers the other's (a block request, the block's header, the
block): nothing guesses those (of the slave's packets that differ from
its last, a table over the last 8 frames' changes on both sides gets a
quarter, knowing the final history), so each turn takes half a round
trip where the cable took none, and a game that takes 2 frames to answer
runs its exchanges at 4 frames a round trip. At 96 ms that is two thirds
of the speed, which the window hides for a few turns; at 400 ms a sixth.

In General-Purpose mode (RCNT bits 15-14 = 10) the cable's four lines
are pins the games drive and read, and the rollback link carries them as
it does transfers: each side sends what its game writes to RCNT with the
session's time (P: entering the mode, a change in it, leaving it, as the
socket cable's state frame), and a side in the mode reads its input pins
from the other's RCNT as it was at its own time (SC from SC, SD from SD,
SI from the other's SO, pulled up where the other does not drive them;
SI falling raises the interrupt when it is enabled). A P for a time this
side has run while reading pins sends it back there. A side that went
back sends its pins from that frame again only if the frames wrote
others (Q, then the P's). While the master reads pins the slave drives,
its history is final only as far as the slave has run, so the master
does not run past what a later P could change. A P older than the frames
kept is taken from the oldest one: the pins are each game's own view of
the other, not a history the two must agree on (not seen in a test).

FFTA needs this. Once in a battle its games set the link up again with a
handshake on the pins: SIOCNT = 0, then RCNT written once a frame, the
master toggling SC and SI (`8055`/`8050`), the slave SD
(`8022`/`8020`), for 110 to 280 frames, over the socket cable too.
Without the pins each game read back only what it wrote, the transfers
came back for some 95 frames and stopped for good, and the games showed
"Link broken" 20 s later (`link.ffta.battle.rollback` is there for it
now). The handshake is a turn a frame, each waiting on the other's last,
which nothing can guess: at 40 ms one way the battle's session waits
37 s in all.

Going back did not restore the battery save: a state load keeps the save
chip as it is by default (the frontends' option, so that an old state
does not undo a game's progress), and the snapshots are loaded the same
way. A frame run again then found the flash chip's bank, the command it
was in the middle of and its bytes as the frames after it had left them:
Emerald reading its save at boot read the other bank (`0x00` for `0xff`),
and a save written while the link goes back, as after a trade, went
through a chip in the wrong state. A snapshot's restore now takes all of
it (`Emulator::emuRestoringSnapshot`), on the Game Boy too. This is the
likely cause of a failure seen once in 12 runs over the simulated Mumbai
link with 40 ms more each way, where Emerald's trade ended in the game's
"Communication error" on both sides after the trade, as the games saved;
both sides' final transfers were the same in the 11 runs that passed. With
the restore, that test passed 20 times in a row over the same link, and
the six Emerald rollback tests four times each; a failure that came once
in 12 is unlikely to stay away for 20, but that is not proof.

`VBAM_ROLLBACK_CHECK=K` is how it was found: every K frames, where no
word waits to be corrected, the link goes back K frames, runs them again
and ends unless the game's state is byte for byte what it was, naming
the frame. `link.emerald.{trade,battle}.rollback.check` run with it.

The slave trails the master by the way from it and a frame and a half
(a paced session; the master runs a frame more now and then until it
leads by that much). A transfer then reaches the slave before its game
is at the transfer's time. Level with the master, the slave had run past
every transfer before it came and went back for each: in Emerald's
battle at 40 ms one way it ran 24,000 frames again in 7,300, and 6,200
trailing, with the same waits and frame rate. The master guesses the
slave's words that much further ahead and goes back further for a wrong
one. Neither player's buttons wait, as each game takes its own at its
own time. Past a round trip of some 220 ms, where the window is at its
longest, the slave does not trail: the master's final history is older
by as much and it waited a tenth to a third more (measured at 300 to
400 ms).

What the players press does not help the guesses. With every change of
either side's buttons and every wrong guess logged by the session's time
(Emerald, 40 ms one way), the trade's wrong guesses fall as often in the
four frames after a press as anywhere (17% of them, in 17% of the time),
and 58% come more than a second after the last press, while the games
exchange a block on their own; the battle's lean towards the presses
(35% in 20% of the time). And a side told of the other's press knows
when the other's words may change, not to what, which only the other's
game can say; knowing when, it could only wait instead of guess, and a
wait costs more than a guess gone wrong. The gaps between presses are
what the guesses already live on: the words repeat while nothing
happens. Button press mode's tests do use them (`doc/link-protocol.md`).

A slave whose port is not in multiplayer mode answers 0xffff, as its
side of the cable reads then, and its registers are left alone.

A reply to the history a transfer has stays its answer when a reply to
another history comes after it (the slave went on to a history the
master has left again): taking the later one made the transfer
unconfirmed again, behind where the slave had been told the history was
final, and a transfer changed there is further back than the slave
keeps frames ("The link fell out of step", once over the Mumbai link). A
side that falls out of step says on stderr how far back it was asked to
go and what for.

The later reply is kept beside it all the same, as the slave's newest:
the slave sends an answer only when it differs from the last it sent,
so its newest answer is the one to the history it has. A master whose
history went from one to another and back twice, quickly, got the
slave's answer to the second while it was in the first again, holding
that one's, and dropped it; the slave got both corrections at once,
found its history as it had been and said nothing more; and the master,
in the second history again, waited for good on an answer already
given (about one FFTA trade in nine over the Mumbai link, both sides at
the end of their windows). A transfer begun again in the history the
newest answer is to takes it.

Going back to a time means going back to the newest frame that starts
*before* it. A frame's snapshot is taken after the frame before it has
run up to that very time, so what happened then is in it. Transfers
start on a grid of 1024 ticks, and about one frame in a thousand starts
on one of its lines: a transfer begun there that the master then moved,
or whose word it had guessed wrong, was gone back to and not run again,
the two histories differed for good, and both sides waited for each
other without end. That was the FFTA battle that now and then never
finished (`link_rollback_tests` has two consoles do little else).

A session that ends (the other player leaves, the connection breaks, the
two sides fall out of step) is not resumed: it starts over as the
cable's does (`doc/link-protocol.md`), the server taking its player back
and the client connecting again until the link is closed. The games run
unlinked meanwhile.

A side also waits when it is more than the window ahead of the other
side's time, whatever is final: the master's history is final while the
games make no transfers, and a master that ran on past a paused slave
stood still at the next transfer until the slave had caught up. So a
pause of one player holds the other after the window
(`link.rollback.pause`), with "Waiting for the other player..." from the
first second until it is back. The one waiting then says where it is
only once for what came in, and every 5 seconds: a paused program reads
nothing, and must not find its connection full.

A player who is gone without a word (a laptop shut, the network lost) is
told from a paused one by the system, which answers for a paused program:
the connection is lost once what was sent has gone unanswered for 15
seconds (`LinkStream::GiveUpAfter()`: `TCP_USER_TIMEOUT`, Windows'
`TCP_MAXRT`, macOS' `TCP_RXT_CONNDROPTIME`), and the session starts over.

A state the player loads between two frames, a rewind and a reset are
part of this side's history: a frame that starts with one starts in that
state when it is run again as well, whatever the frames before it now
lead to (`FrameTape::MarkChanged()`). Otherwise the next correction from
the other side would undo it.
