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
   the Emerald, Advance Wars and FFTA sessions at 40 ms one way, with
   their frame rates.
3. Better guesses: words by pattern (repeats, counters, periodic
   packets), and a client guessing the master's transfers, which come at
   regular times in most games.
4. Three and four players (the server relays the clients' events), the
   Game Boy's serial link, and the clock sync.
5. The frontends' Start Network Link dialogs offer the mode.
