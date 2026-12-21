# Rollback link (design; in progress)

This is the design of a third way to run the network link, next to the
"link protocol" mode and button press mode (`doc/link-protocol.md`). It
is being built in stages (see "Stages"); nothing of it is in a release.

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
   (the Game Boy's 4.19 MHz cycles x 4) from the start of the session,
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

Emerald's link should then hold 60 fps over continental distances;
FFTA's will need better guesses (its packets have structure: counters,
checksums, repeated headers) or will run at the causal limit. The tests
measure it.

## Stages

1. Raw in-memory snapshots for both cores, and a rollback driver in the
   core's frame (`GBA::emuMain()`, so every frontend gets it): a ring of
   snapshots and recorded inputs, restore and replay with the output
   muted. A test forces rollbacks into a game and checks that every
   frame comes out as it did without them.
2. The GBA multiplayer cable with two players: the session clock, the
   events, prediction, rollback and corrections, over the network
   link's connection as a mode of its own (the banner's mode
   `rollback`, chosen by the server as button press mode is). Tests:
   the Emerald sessions, unthrottled and at 40 ms one way
   (`link.emerald.*.rollback*`).
3. Better guesses: words by pattern (repeats, counters, periodic
   packets), and a client guessing the master's transfers, which come at
   regular times in most games.
4. Three and four players (the server relays the clients' events), the
   Game Boy's serial link, and the clock sync.
5. The frontends' Start Network Link dialogs offer the mode.

## Where it stands

Stages 1 and 2 are done for the GBA multiplayer cable with two players
(`src/core/gba/linkRollback.cpp`). Turned on with `SetLinkRollback()`
on the server; no frontend offers it yet. On the connection, after the
ready packet, each message is a type byte and little-endian fields:

| Type | From   | Fields                                   | Meaning                               |
|------|--------|------------------------------------------|---------------------------------------|
| T    | master | index, start time, word, speed           | it started transfer `index`           |
| X    | master | index                                    | transfers from `index` on are void    |
| R    | slave  | index, its word, key                     | its word in transfer `index`          |
| H    | both   | now, final time, wall ms, echo, held     | every frame: where it is              |
| G    | both   |                                          | goodbye                               |

The key is a hash of every transfer before `index` (start time, master's
word) and of `index`'s start time, so a master takes a reply only for
the history it has; a reply for another one (a transfer the master since
voided) is ignored. The master's word in `index` is not in it: the slave
latches its own word at the same instant, so a master that went back and
starts the transfer again at the same time with another word keeps the
answer it had (this took the 40 ms trade's waits from 25 s to 18, and
its lowest 5 s from 21-26 frames a second to 36-44). The master
completes a transfer with the reply when one is there, and with a guess
otherwise. The guess is what the slave answered before after the same
words: the master's two words before, the slave's word before and the
master's word in the transfer, learned from the replies as they come
(up to 3 answers each, the most frequent taken). In a context it has
not seen it takes, of three guesses (the slave's last word, the
master's word in this transfer, and the master's word in the one
before), the one that was right most often lately, which in Emerald is
the second 98% of the time. The table knows the turns of the protocol
that those miss, where the master starts a command while the slave
still sends its last word: at 40 ms each way it halved the wrong
guesses (Emerald battle 3,900 to 1,860, trade 1,820 to 900), took the
battle's waits from 65 s to 30 and its average from 43 frames a second
to 53 (lowest 5 s 15-17 to 24-29), and the trade's from 20 s to 14 and
55 to 56 (lowest 24-28 to 32-33). A wrong guess rolls the master back to
the transfer's end.

A side stops to wait when its present is more than the window ahead of
the history both sides agree on: (round trip x 2 + 60 ms) in frames,
from 10 to 56 (the history keeps 64). The heartbeats give the round trip
and how far apart the two clocks are; a side more than 1.5 frames behind
the other's last word (plus half the round trip) runs a frame more, one
in 8 (in 2 when 6 behind), silently: it shows and plays nothing
(`Emulator::emuSilent`), so it takes no time a frontend's pacing, by the
clock or by the sound, would make up, as it does a frame the side ahead
lets go. Only a side whose host waits 5 ms or more on average between a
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

The waits are in the games' data exchanges: each wrong guess costs a
round trip. On the final history Pokémon's slave sends the master's
word in the same transfer 99.67% of the time; the misses come where the
master starts a command (`cafe`, `0011`, `961e`) and the slave still
sends `0000`, in runs of 1 to 7, and a branch run on a wrong guess makes
more of them (861 of a trade's 2,110 were a transfer guessed wrong
before). That is stage 3's work.
