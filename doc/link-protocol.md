# The network link protocol

This is the protocol two or more VisualBoyAdvance-M instances speak to
link their games over TCP: the GBA link cable (multiplayer and
General-Purpose modes), the Game Boy link cable and the GBA Wireless
Adapter, in either of two protocols, of which the server chooses one
for the session: the link protocol, each game on its own player's
machine with the link's transfers on the network, or button press mode,
every game on the server with the other player's buttons, pictures and
sound on the network. It describes what `src/core/gba/gbaLink.cpp`,
`src/core/gba/internal/gbaLinkStream.cpp`,
and `src/core/gba/linkButtons.cpp` do, closely enough to write a peer
that links with them. The version
described is 5 (`link_banner::kVersion`, in
`src/core/gba/internal/linkBanner.h`).

Two other links exist and are not covered. The same-machine link
(`LINK_CABLE_IPC`, `LINK_RFU_IPC`, `LINK_GAMEBOY_IPC`) runs over shared
memory and semaphores and is local only. The Dolphin link
(`LINK_GAMECUBE_DOLPHIN`) connects to the Dolphin emulator's GBA JoyBus
socket as a client and speaks Dolphin's protocol.

## Overview

### Roles

One instance is the server and the others are its clients. The server
is player 0, the master of the cable; the clients are players 1 to 3,
numbered in the order the server took their connections. The user
interface shows each number plus one ("Player 2"). A session has one
server and one to three clients (`IsValidClientTopology()`); the Game
Boy link carries transfers only with exactly one client.

The clients connect only to the server. There is no traffic between
clients: where one client's data reaches another (the GBA cable with
three or four players, the Wireless Adapter), the server relays it.

### Link types

What the server links is its port, named in the banner:

| Port | Link mode            | What it carries                                  |
|------|----------------------|--------------------------------------------------|
| 0    | `LINK_CABLE_SOCKET`  | GBA link cable: multiplayer and General-Purpose  |
| 1    | `LINK_RFU_SOCKET`    | GBA Wireless Adapter                             |
| 2    | `LINK_GAMEBOY_SOCKET`| Game Boy link cable                              |

Both ends must link the same port. Each port has its own framing in the
session stream (below).

### The two protocols, and who chooses

A session speaks one of two protocols, and the server chooses which. Its
banner, the first thing a client reads, names the mode, and the client
links the way it says: a client has no setting for it, and one that
does not know the mode it reads refuses the server (see "Checking the
banner"). A session keeps its mode until it ends; to change it the
server stops and starts the link again.

| Protocol     | Banner mode | Where the games run                 | What crosses the network                                            | Sections                                                        |
|--------------|-------------|-------------------------------------|---------------------------------------------------------------------|-----------------------------------------------------------------|
| Link         | "link"      | each on its own player's machine    | the link's transfers                                                | "GBA link cable" to "Wireless Adapter"                          |
| Button press | "buttons"   | all on the server                   | the other players' buttons one way, their picture, sound and battery saves back | "Button press mode"                                             |

Both begin with the same handshake and count the bytes of the same
session stream, so a dropped connection is resumed the same way in
either ("Reconnect and resume"). They differ in what the stream carries
after the ready packet, and in one more thing: the link protocol sends
its bytes as datagrams as well ("Datagrams"), and button press mode uses
the connection alone. Either takes two to four players, but for the
Game Boy's cable, which is for two: three or four Game Boys are on a Four
Player Adapter, in button press mode or the rollback mode
(`doc/link-rollback.md`) only.

The link protocol makes every transfer of the games a round trip, so a
game that makes many slows down with the distance; button press mode
runs at full speed whatever the network does, and the other players'
buttons take effect a round trip late instead.

A third mode, "rollback2", is a variant of the link protocol for all
three ports and as many players: each game runs on without waiting for
the others' transfers, on a guess, and goes back and runs its frames
again where the guess was wrong. It keeps full speed over continental
distances, with every player's buttons taken at once; its design and
messages are in `doc/link-rollback.md`. Hence the dialogs' advice: "If
the game runs slowly, use Rollback, or Button press mode if that is still
slow. The server chooses the mode."

In the wx and Qt ports the choice is the Start Network Link dialog's
"Mode", "Link protocol", "Rollback" or
"Button press", which is only there with "Server" picked. Rollback is
saved as `GBA/LinkRollback` (0 or 1), and is `SetLinkRollback()` in the
core. Button press mode is saved as `GBA/LinkButtons` (0 or 1), with player
2's ROM in `GBA/LinkButtonsROM` and players 3's and 4's in
`GBA/LinkButtonsROM3` and `GBA/LinkButtonsROM4`. In the core it is
`SetLinkButtonsHost()`, called before the server starts listening
(`src/core/gba/linkButtons.h`).

### Transport

The link runs over one TCP connection between the server and each
client. The server listens on TCP port `IP_LINK_PORT`, 5738 by default,
at `IP_LINK_BIND_ADDRESS` ("*", every interface, by default; a
non-local address falls back to every interface with a warning). Every
connection, at both ends, has `TCP_NODELAY` set: the link's frames are
a few bytes each and a reply waits on most of them.

The session's bytes also go as UDP datagrams between the same two ports
(see "Datagrams"); nothing depends on them.

When a server starts listening, it asks the router to forward its port
over UPnP in the background, for TCP and, where the router takes it, for
UDP (`src/core/gba/linkUpnp.*`; option
`GBA/LinkUPnP`, never on a loopback address). This is outside the
protocol: nothing on the link waits for it.

### Phases

A connection goes through two phases:

1. The handshake, in SFML packets (below): the server's banner, the
   client's hello, and once every client is in, the server's ready
   packet.
2. The session stream: everything after the ready packet. Its contents
   depend on the port. Both ends count its bytes, which is what lets a
   dropped connection be resumed.

## Packet encoding

The handshake, the resume and the Wireless Adapter's session all use
SFML's packet format (`third_party/sfml/src/SFML/Network/Packet.cpp`):

- A packet on TCP is a 32-bit big-endian length, then that many bytes of
  data.
- Integers are written big-endian at their own size: `uint8`, `uint16`,
  `uint32`, `uint64`, `int32`.
- A `bool` is one byte, 1 for true and 0 for false; a nonzero byte reads
  as true.
- A string is a `uint32` length followed by that many bytes, with no
  terminator.

A packet with no data (the four bytes `00 00 00 00`) is a valid packet;
the Wireless Adapter uses it as its goodbye. In the session stream a
receiver passes over a packet longer than 1 MiB (`kMaxPacketBytes`), as
it comes in, and reads the one after it.

What a receiver cannot make sense of during a session never ends it: a
packet whose fields are cut short, of a type it does not know, or
otherwise invalid is left out, and in the streams without packets it goes
on to the next byte that starts a frame.

The GBA cable and the Game Boy cable do not use SFML packets after the
handshake. Their frames are raw bytes, and their multi-byte fields are
little-endian.

## Connection and handshake

### Sequence

1. The client connects to the server. While the connection is refused
   or not up, it tries again every 500 ms (`kConnectRetryMs`) for as
   long as the user lets it; there is no deadline.
2. The server accepts the connection, gives it the next player number,
   and sends the banner.
3. The client reads the banner, checks it (below), and answers with a
   hello.
4. The server takes connections until it has `numslaves` clients, then
   waits for each client's hello. One that is gone, or never says it,
   gives its place back (see "The hello").
5. Once every client has said hello, the server
   sends each client, in player order, a ready packet, and the session
   starts on each connection.
6. The client, on reading the ready packet, starts its session.

The server's session byte count starts right after it has sent the
ready packet, and the client's right after it has read it. The ready
packet itself, and everything before it, is not part of the session.

### The banner

The first packet a server sends on every connection: a new player's
during the handshake, and anyone's that connects while a session runs
(a returning player, see "Reconnect and resume").

| Field   | Type   | Meaning                                                    |
|---------|--------|------------------------------------------------------------|
| name    | string | "VBA-M link" (`link_banner::kName`)                        |
| version | uint32 | the protocol version, 5 (`link_banner::kVersion`)          |
| mode    | string | how the server links: "link" or "buttons"                  |
| port    | uint8  | what it links: 0 GBA cable, 1 Wireless Adapter, 2 Game Boy |
| build   | string | the server's VBA-M version (`kVbamVersion`)                |
| player  | uint16 | the player number given to this connection: 1 to 3, or 0   |
| players | uint16 | how many clients the server takes (`numslaves`), 1 to 3    |
| session | uint64 | the session's id, never 0                                  |

The player number is 0 in the banner a server sends to a connection it
takes while a session runs: such a connection is not a place in the
session.

As an example, the banner a server of build "2.2.0" linking the GBA
cable for one client sends that client, in session 0x0123456789abcdef,
is these 52 bytes (the packet's length first):

    00 00 00 30                    packet length, 48
    00 00 00 0a 56 42 41 2d        "VBA-M link"
    4d 20 6c 69 6e 6b
    00 00 00 05                    version 5
    00 00 00 04 6c 69 6e 6b        "link"
    00                             port 0
    00 00 00 05 32 2e 32 2e 30     "2.2.0"
    00 01                          player 1
    00 01                          1 client
    01 23 45 67 89 ab cd ef        session id

The modes:

- "link" (`link_banner::kModeLink`): each player's game runs on its own
  machine, and the link's transfers go over the network.
- "buttons" (`link_banner::kModeButtons`): the server runs every game,
  and a client sends its buttons and gets the picture and sound back
  (see "Button press mode"). The client follows the server's mode: it
  has nothing to set.
- "rollback2" (`link_banner::kModeRollback`): as "link", but each game
  runs on without waiting for the others' transfers, on a guess, and runs
  its frames again when the truth arrives. A server offers it when told
  to (`SetLinkRollback()`), and the connection then carries the rollback
  link's messages instead of the port's, after the ready packet; the
  design and the messages are in `doc/link-rollback.md`. (The builds
  that linked only two players on the GBA cable this way named the mode
  "rollback". The messages differ, so neither links with the other.)

The session id is a random 64-bit number (splitmix64 over the clock, an
address and `std::random_device`), never 0. The server picks a new one
when it starts listening and every time the session starts over.

### Checking the banner

A client reads the banner and refuses the server, closing the
connection with a message, when:

| Condition                                   | Message says                      |
|---------------------------------------------|-----------------------------------|
| the packet does not begin "VBA-M link"      | the server runs an older version  |
| `version` is not 5                          | both versions, the server's build |
| a field is missing                          | "Invalid link server response."   |
| `mode` is not "link", "buttons" or "rollback2" | the mode, as unknown           |
| `port` is not the port the client links     | both link types                   |
| `players` is not 1 to 3                     | "Invalid link server response."   |
| `player` is not 1 to `players`              | "Invalid link server response."   |

A server older than version 2 has no banner: its first packet began
with the player number and the number of players, which, read as the
length of the name string, fails the first check. On another version
the client still reads `mode`, `port` and `build` at their version 2
places, to name the server's build in its message.

A client that has accepted a banner takes its player number and the
number of players from it and keeps the session id.

### The hello

The client's answer to the banner.

| Field   | Type   | Meaning                                                    |
|---------|--------|------------------------------------------------------------|
| magic   | uint32 | 0x56424d32, "VBM2" (`link_banner::kHelloMagic`)            |
| version | uint32 | the client's protocol version, 5                           |
| session | uint64 | 0 on a first connection; the session's id when resuming    |
| player  | uint16 | 0 on a first connection; the client's number when resuming |
| rx      | uint64 | 0 on a first connection; when resuming, bytes received     |

When resuming, `rx` is how many bytes of the session stream the client
has received from the server.

During the handshake the server reads all five fields but uses only
`magic` and `version`; a hello too short for the five counts as wrong.
A hello with both right makes the connection resumable on the server's
side. A client that takes the banner always says hello, so one that
says something else, closes the connection, or says nothing within 5
seconds of the banner (`kHelloMs`) is no player (a port scan, a browser,
a player who gave up): the server closes its connection and gives its
place, and its number, to the next that connects. The same goes for one
that said hello and left while the server waited for the others. The
session starts once every place has a player who has said hello.

Whether the connection is resumable is the server's call: the ready
packet tells the client, so the two ends agree. To a server in button press mode the
hello has more fields (see "Button press mode").

### The ready packet

| Field     | Type | Meaning                                       |
|-----------|------|-----------------------------------------------|
| ready     | bool | true (1)                                      |
| resumable | bool | the server took the client's hello: the       |
|           |      | connection can be resumed                     |

A client that has its player number waits for a packet whose first
field reads as true; any other packet is ignored. Once it has it, the
session starts and the link is up, resumable or not as the second
field says.

## The session stream

After the ready packet each connection is a byte stream
(`LinkStream`). There is no framing, sequence number or
acknowledgement at this level: each port frames its own messages on
it (below). What the stream adds is the count of bytes sent and
received since the session started, in each direction, over every
connection the session has had, and a log of the last bytes sent.

A connection is resumable when the server received a valid hello from
the client, as its ready packet said. In a resumable session the
loss of the TCP connection suspends the stream instead of ending the
session. What a side sends meanwhile is kept, and the client connects
again and the two exchange their counts (see "Reconnect and resume").
Each side keeps the last 4 MiB it has sent (`kMaxReplayBytes`; 256 KiB
on classic Mac OS) for this. In a session that is not resumable, a lost
connection ends it.

### Datagrams

TCP delivers in order, so one lost packet holds back everything sent
after it until it has been sent again, a round trip or more later. Over
a path across the world that loses one packet in a hundred, a link that
sends a hundred a second stands still a third of the time. So each send
on a stream (of at most 1024 bytes) also goes as a UDP datagram, with as
many of the three sends before it as fit in 1024 bytes, and the receiver
takes each byte from whichever brings it first: the bytes are numbered,
so it knows what it has. A datagram that is lost is made up for by the
next one, a few milliseconds later, and the connection brings whatever
the datagrams did not.

A datagram:

| Field    | Type    | Meaning                                         |
|----------|---------|-------------------------------------------------|
| magic    | 4 bytes | "VBLD"                                          |
| key      | uint64  | the session's id, from the banner               |
| sender   | uint8   | the sender's player number (0: the server)      |
| receiver | uint8   | the receiver's                                  |
| offset   | uint64  | the number in the session of the first byte     |
| data     |         | the stream's bytes from there (1 to 1024)       |

Integers are big-endian. The server's socket is bound to the link's
port on the address it listens on; a client's is bound by the system
when its first datagram goes. A client sends to the address and port
its connection goes to. The server sends a player's datagrams to where
that player's last valid one came from, so it sends none before one has
come. A datagram is valid when its key and player numbers are a
stream's and its offset is not past what the stream has by more than
256 KiB.

A datagram that starts past the bytes the receiver has (more datagrams
were lost than the next ones repeat, or a longer send, which goes by
the connection only, came between) is kept, up to 256 KiB of them, and
taken once the connection has brought what is missing: the stream is
then level with the datagrams again instead of behind them for good.
The connection's bytes that a datagram brought first are skipped as
they come.

Nothing else changes: a session is lost, suspended and resumed by its
TCP connection alone, and a suspended stream takes no datagrams (the two
ends exchange their counts, and the new connection starts from them). A
side that has heard no valid datagram sends its own for 5 s, then tries
again for 5 s every 50 s: a server without them (an older version, or
the session id 0), or a path that does not pass them (no UDP port
forwarded, a firewall), costs a few packets. `VBAM_LINK_DATAGRAMS=0` in
the environment turns them off, for comparing. Button press mode's
connection is not a stream and has none.

Over a simulated path from Europe to India (120 ms and 100 ms each way
with 20 ms of jitter, 1% of the packets lost each way), Emerald over the
rollback link at real time (`link.emerald.*.rollback.paced` and
`.paced.tcp`, between two hosts) waited 22 s in the trade and 46 s in the
battle with the datagrams, and 40 s and 100 s with the connection alone;
it ran 52 and 43 frames a second on average instead of 47 and 33.

### Goodbye

A side that ends the session (the user stops the link, loads another
game, quits, or the session starts over) first sends its peers a
goodbye in the port's terms:

| Port             | Goodbye                                             |
|------------------|-----------------------------------------------------|
| GBA cable        | the 4-byte frame `04 e0 00 00` (`kLinkGoodbyeByte`) |
| Wireless Adapter | an SFML packet with no data, `00 00 00 00`          |
| Game Boy cable   | the 3-byte frame `04 00 00` (`kGBFrameGoodbye`)     |

The Game Boy cable's goodbye goes only on a resumable connection; on
one that is not, the peer sees the connection close.

It then sends what is still queued, shuts the connection down for
writing, and reads and drops what the peer still sends for up to 250 ms
(`kGoodbyeLingerMs`) before it closes, so the goodbye is not lost to a
reset. No answer to a goodbye is expected.

A side that reads a goodbye takes the session as over and starts it
over (see "Reconnect and resume"): it does not try to resume it. A
server that reads a goodbye from one client sends the goodbye to its
other clients too.

## GBA link cable

Port 0. The session carries the multiplayer mode's transfers, the
normal mode's (8-bit and 32-bit) and the General-Purpose mode's pin
states. UART mode is not carried: each side's game sees a cable with
nothing at the other end.

### Frames

Every frame begins with its length in bytes, including that byte. A
frame is one of:

| Length | Sent by | Frame                                            |
|--------|---------|--------------------------------------------------|
| 8      | server  | transfer start, one client                       |
| 10     | server  | transfer start, two clients                      |
| 12     | server  | transfer start, three clients                    |
| 16     | server  | normal mode transfer                             |
| 4      | either  | client's reply, General-Purpose state, goodbye   |

The second byte tells the 4-byte frames apart:

| Byte 1     | Frame                                    |
|------------|------------------------------------------|
| 4, 8, 12   | a client's reply (the player number × 4) |
| 0xe0       | goodbye                                  |
| 0xe1       | General-Purpose state (`kLinkGpByte`)    |

A client takes a frame of length 4, 8, 10, 12 or 16 from the server; the
server takes only length 4 from a client. A frame of length 4 must
have the second byte of a goodbye, a General-Purpose state or (to the
server) a reply; a longer one must be of the length for the session's
players, with a second byte of at most 3, the speed, or of 16 with the
second byte 0xe2 (`kLinkNormalByte`). A byte that starts
no such frame is passed over. A side takes a frame only once all of it is in; a frame
partly in stays in the stream for the next read.

### Transfer start (server to client)

| Offset | Type   | Meaning                                                  |
|--------|--------|----------------------------------------------------------|
| 0      | uint8  | length: 8, 10 or 12                                      |
| 1      | uint8  | baud rate, SIOCNT bits 0-1                               |
| 2      | uint16 | the master's word (its SIOMLT_SEND), little-endian       |
| 4      | int32  | the master's gap, little-endian                          |
| 8      | uint16 | with two or three clients: the first other client's word |
| 10     | uint16 | with three clients: the second other client's word       |

The baud rate is 0 for 9600, 1 for 38400, 2 for 57600 and 3 for 115200
bits a second. The master's gap is its emulated time, in 16.78 MHz
cycles, from the end of its previous transfer (that transfer's start
plus its length, below) to this start; it is never negative.

The other clients' words are those of the previous transfer, in
ascending player order, leaving out the receiving client's own: with
three clients, player 1 gets players 2 and 3, player 2 gets 1 and 3,
player 3 gets 1 and 2. Before any transfer they are 0xffff.

### Reply (client to server)

| Offset | Type   | Meaning                                            |
|--------|--------|----------------------------------------------------|
| 0      | uint8  | 4                                                  |
| 1      | uint8  | the client's player number × 4                     |
| 2      | uint16 | the client's word (its SIOMLT_SEND), little-endian |

The server does not read byte 1 beyond the goodbye and
General-Purpose values.

### A transfer

The master (server) starts a transfer when its game writes SIOCNT with
the start bit in multiplayer mode:

1. Before its first transfer start of the session it sends each client a
   General-Purpose state frame with its RCNT (a keepalive, below).
2. It sends each client a transfer start, sets SIOMULTI0 to its word
   and SIOMULTI1-3 to 0xffff, and counts its time from 0.
3. When its emulated time reaches the transfer's length (the table
   below, by number of clients and baud rate), it reads one reply from
   each client. It waits for them as long as they take: a client that
   is slow only holds the master's game, as on a cable. A
   General-Purpose frame that comes instead of a reply is taken (below)
   and the reply read after it.
4. With every reply in, it sets SIOMULTI1-3 to the clients' words,
   raises the serial interrupt if the game enabled it, and ends the
   transfer.

A client:

1. Takes the start: the master's word, the baud rate, the master's gap
   and the other clients' words. If its own game has the port in
   General-Purpose mode, it answers at once with a reply whose word
   is 0xffff (not taking part, `SendNotTakingPart()`): on a cable the
   master's transfer completes all the same and reads 0xffff there.
2. Waits until its own emulated time since the end of its previous
   transfer reaches the master's gap, so its game has the same time
   between transfers as the master's. If it is behind by more than 10
   frames (`kMaxLinkClockLagTicks`), it does not wait.
3. Sends its reply with its game's word, and sets SIOMULTI0 to the
   master's word.
4. With one client: when its emulated time reaches the transfer's
   length, it sets SIOMULTI1 to its own word and SIOMULTI2-3 to 0xffff,
   raises the interrupt and ends the transfer. Nothing more for this
   transfer comes over the network.
5. With two or three clients: the other clients' words for this
   transfer come in the master's next transfer start. When its time
   reaches the transfer's length it reads the next frame from the
   master, sets SIOMULTI1-3 from it and ends the transfer; that frame
   then starts the next transfer at step 2. A client's transfer
   therefore ends no earlier than the master's next start.

Transfer lengths, in 16.78 MHz cycles (`trtimeend`):

| Clients | 9600   | 38400 | 57600 | 115200 |
|---------|--------|-------|-------|--------|
| 1       | 72527  | 18132 | 12088 | 6044   |
| 2       | 106608 | 26652 | 17768 | 8884   |
| 3       | 133692 | 33423 | 22282 | 11141  |

There is no timeout on a transfer: a peer that stops only stops the
transfer. Only a lost connection or a goodbye ends one.

### Keepalive

Between transfers, the master sends each client a General-Purpose
state frame with its current RCNT every 4 frames of its emulated time
without a transfer start (`kSockKeepaliveTicks`, 4 × 16777216 / 60
cycles), once it has started a transfer in the session. Outside
General-Purpose mode the frame means "the master runs, with nothing to
send". A receiver caches the RCNT as for any General-Purpose frame; in
multiplayer mode, a peer's RCNT outside General-Purpose mode drives no
pins, so it has no other effect.

How a client uses it is a timing policy: a client that is more than 3
frames (`kMaxLinkClockAheadTicks`) ahead of the master's transfers, with
its game's serial interrupt enabled, stops emulating until the master's
next start. Each keepalive since that start lets it run 4 frames more,
the time the master ran, so the client keeps to the master's time
whatever the round trip; silence keeps it held, as the master is not
running. Against a master that has never sent a keepalive it lets go
after 1 second of silence (`kSockHoldDryMs`).

## Normal mode

Games send more in it than in multiplayer mode: those that boot the
other GBAs over the cable (Single-Pak) then send them their pictures and
maps so, 32 bits at a time. The cable takes words one way. Each GBA's
output goes to the next one's input, and the first player's own input is
grounded: it reads zeros. The second player gets the word of this
transfer, the third player the one that the second had in the last, and
the fourth that of the one before.

The master (server) sends each client a frame when its game writes
SIOCNT with the start bit and the internal clock, in 8-bit or 32-bit
normal mode:

| Offset | Type      | Meaning                                         |
|--------|-----------|-------------------------------------------------|
| 0      | uint8     | 16                                              |
| 1      | uint8     | 0xe2 (`kLinkNormalByte`)                        |
| 2      | uint8     | + 2: 2 MHz, not 256 kHz; + 4: 32 bits, not 8    |
| 3      | uint8     | 0                                               |
| 4      | int32     | the time since the last transfer (see below)    |
| 8      | uint32    | the word, 8 bits in its low byte                |
| 12     | 2 uint16  | the other clients' words in the last multiplayer transfer |

All are little-endian. The time counts from the end of a multiplayer
transfer and from the start of a normal mode one. The master waits for
nothing: its side of the transfer ends after 8 or 32 bits by its own
clock (64 or 8 cycles a bit), and no answer comes. The client gets to the
transfer when as much of its time has passed, takes the word into
SIODATA8 or SIODATA32 after as long, clears its start bit and raises the
serial interrupt if its game asked for it. A client whose game is in
another mode, or has not set its start bit, takes no word, though the
next client gets it.

On the IPC link the master puts the same into a ring of 4,096 transfers
in the shared memory.

## General-Purpose mode

In General-Purpose mode (RCNT bits 15-14 = 10) the four cable lines are
pins the games drive and read. Each side tells the other its RCNT, and
each works out its input pins from the other's.
The rollback link carries the same with its own messages, stamped with
the session's time (`doc/link-rollback.md`).

### State frame

| Offset | Type   | Meaning                          |
|--------|--------|----------------------------------|
| 0      | uint8  | 4                                |
| 1      | uint8  | 0xe1 (`kLinkGpByte`)             |
| 2      | uint16 | the sender's RCNT, little-endian |

A side sends it when its game writes RCNT, if the value differs from
the last one it sent and either the new value or the last one sent is
in General-Purpose mode: entering, changing in and leaving the mode
are all sent. A side whose RCNT was set before the session started
sends it once, when it first services General-Purpose mode. A client
sends its frames to the server; the server sends its own to every
client. The server does not relay one client's state to another: the
mode is exact for two players only.

### Merging

A side keeps the last RCNT it received from each peer. For each of its
own pins that is an input (RCNT bit 4 + pin clear), the level is the
logical AND of the levels the peers drive on the wire connected to it,
and 1 (pulled up) when no peer drives it. A peer drives a pin only
when its RCNT is in General-Purpose mode and its direction bit for the
pin is set. The wires connect SC to SC, SD to SD, and each side's SO to
the other's SI (`kGpPeerPin`). Output pins read back their own latch.
When SI is an input, the serial interrupt is enabled (RCNT bit 8) and
SI falls from 1 to 0, the side raises the serial interrupt.

While its own game is in General-Purpose mode, a side reads its frames
every quarter frame. A state frame is cached, a goodbye or lost
connection ends the session, a master's transfer start is answered with
the not-taking-part reply, and a client's reply left from before the
mode switch is dropped.

## Game Boy link cable

Port 2. One client only: a server set up for more players does not
start, unless it is in the rollback mode, whose banner has the port 2 and
two or three clients for a Four Player Adapter.

### Frames

Every frame begins with its kind:

| Kind | Name    | Length | Rest                                         |
|------|---------|--------|----------------------------------------------|
| 0x01 | request | 3      | sequence number (uint8), the sender's byte   |
| 0x02 | reply   | 3      | the request's sequence number, the byte      |
| 0x03 | busy    | 3      | the request's sequence number, 0xff          |
| 0x04 | goodbye | 3      | 0, 0                                         |
| 0x05 | time    | 5      | the sender's link time, uint32 little-endian |

Kinds 4 and 5 are sent and accepted only on a resumable connection
(the lockstep, below). A byte that is no frame's kind, or is 4 or 5 on
a connection that is not resumable, is passed over.

### Transfers

A game that clocks a transfer itself (internal clock, `gbStartLink()`)
makes a request:

1. It numbers the request with its own counter, one more than its last
   request's (a `uint8`, wrapping; the first is 1).
2. On a resumable connection it first sends a time frame.
3. It sends the request with its byte and waits for an answer with the
   same number, up to the link's timeout (500 ms, `linktimeout`).
4. A reply gives the game the reply's byte. A busy answer, or no answer
   in time, gives it 0xff: on a cable nothing was shifted in. An answer
   with another number is a late one to an earlier request, and is
   dropped.

A game that listens (external clock, `gbLinkUpdate()` at each serial
tick, and `gbLinkListenNow()` as it arms the transfer) takes the oldest
request that has come, answers it with a reply carrying its own byte
and the request's number, and gets the request's byte. A side keeps up
to 16 requests; past that the oldest is dropped.

A request that comes while the side is clocking a transfer of its own:

- On a connection that is not resumable, either side answers it busy at
  once.
- On a resumable one, the server answers it busy at once, and the
  client keeps it, for its game to answer when it next listens. When
  both games clock at the same moments, the server's transfer goes
  through.

### Lockstep

On a resumable connection each side tells the other its link time, and
neither runs far past the other. The link time counts half machine
cycles (the same at either CPU speed; 35112 a frame) from the start of
the session.

- A side sends a time frame whenever its time has gone a quarter frame
  (`kGBTimeQuantum`, 8778) past the last time it sent, and before every
  request. The time it sends is its own minus what it has skipped
  (below).
- A side records with each request the time the peer last told it (its
  own, if the peer has told none yet). A request the side's game has
  not been listening for, after more than two frames
  (`kGBNotListening`, 70224) of the side's time past that, is answered
  busy, unless the game listened at or after that time and less than
  two frames ago: it is between two transfers, and takes the request
  when it arms the next.
- A side takes a request only once its game has run, since its own last
  transfer, the time between that request's and the last one it
  answered (at most 65280, `kGBGapMax`; not after its game has clocked
  a transfer itself since). On a cable the two games run on one clock,
  and a listening game loads its next byte in the time the clocking
  game's own delay leaves it; without this a listening game that ran
  slower could be sent the next byte before it had loaded its own.
- A side that has heard the peer's time, has no request waiting, and is
  more than a window ahead of the peer's last told time sends its time
  and waits for the peer. The window is one frame (`kGBWindowActive`)
  while the link is in use, and 30 frames (`kGBWindowIdle`) otherwise;
  the link is in use for 120 frames (`kGBActiveSpan`) after a request
  is made, received or listened for.
- A side stops waiting for a peer that has said nothing for 250 ms
  (`kGBDryMs`). When the peer next tells its time, the side adds what
  it is ahead of it to what it has skipped, so the two are level again.

These are timing policies: only the time frame and its unit are part
of the wire format.

## Wireless Adapter

Port 1. The session is a stream of SFML packets, one per exchange in
each direction. Every packet has data; an empty one is the goodbye.

### Exchanges

Each side runs an exchange every 3000 cycles of its emulated time:

- The server sets its link time to 0, reads every packet that has come
  from each client, then sends each client one packet.
- A client sends the server one packet, then reads every packet that
  has come from the server.
- After an exchange, each side empties its queues of data for the other
  players.

Pacing is a timing policy. The server counts, per client, the packets
it has sent beyond those it has received; past 374
(`RFU_SOCKET_MAX_LEAD`, about four frames) it waits up to 166 ms for
one. A client runs one exchange for each server packet: with none in
hand it waits up to 166 ms for one, and runs the exchange without one
if none comes. A packet that says more of itself than it holds is left
out, as if it had not come.

### Data record

The game's data travels in records, each queued for one player:

| Field | Type        | Meaning                                    |
|-------|-------------|--------------------------------------------|
| len   | uint8       | the number of words that follow            |
| data  | len × uint32| the words                                  |
| from  | uint8       | the sending player's number                |

A receiver replaces a `from` that is not a player of the session with
the number of the player that sent the packet (0, the server, at a
client).

A record list is a `uint8` count `n`, then `n + 1` records: the `n`
records queued, and the record at the queue's next free place, whatever
it holds. A receiver appends the first `n` at the back of its queue and
leaves the last. A queue holds 255 records; with that many unread it
takes no more until the game has received some.

### Client to server

| Field        | Type        | Meaning                                    |
|--------------|-------------|--------------------------------------------|
| is host      | bool        | the client's game is hosting a room        |
| request id   | uint16      | the client's `rfu_reqid`                   |
| broadcast    | 7 × uint32  | only if host: the client's broadcast data  |

then, for each player p of the session other than the client, from 0
up:

| Field        | Type        | Meaning                                    |
|--------------|-------------|--------------------------------------------|
| client index | uint16      | the client's `rfu_clientidx[p]`            |
| host flags   | uint8       | the client's `rfu_is_host[p]`              |
| records      | record list | the data the client queued for player p    |

The server takes the request id and, when present, the broadcast data
as the client's; without it the client has no room open, and the first
word of its broadcast data, which says so, becomes 0. The client index and host flags of every other player
replace the server's. Records for player 0 join the server's own
queue; records for another client join the server's queue for that
client, and go to it in the server's next packet.

### Server to client

For a client c, the server sends, for each player p of the session from
0 up:

| Field        | Type        | When                | Meaning                        |
|--------------|-------------|---------------------|--------------------------------|
| is host      | bool        | p is not c          | p has a room open              |
| request id   | uint16      | p is not c          | p's `rfu_reqid`                |
| broadcast    | 7 × uint32  | p is not c, is host | p's broadcast data             |
| client index | uint16      | p is c              | `rfu_clientidx[c]`             |
| host flags   | uint8       | p is c              | `rfu_is_host[c]`               |
| records      | record list | p is c              | the data queued for c          |

and then:

| Field     | Type  | Meaning                |
|-----------|-------|------------------------|
| link time | int32 | the server's link time |

The client takes the link time as its own. The server sets its link
time to 0 at the start of every exchange, before it sends, so the
field is always 0.

A player has a room open while the first word of its broadcast data is
not 0, and any number of them may. The client takes the data of those
that have, and closes the rooms of the others: a game that looks for
rooms is shown all there are. (Builds before 2026-12-24 sent the data of
one player, the last client that had ever hosted, or the server when
none had, so that a room the server opened after that was never seen by
a client, and a room that was closed stayed.)

## Button press mode

In the "link" mode every transfer the games make crosses the network,
and a game that makes many, each waiting on the one before, slows down
with the round trip. In button press mode the server runs all the games:
its own, and each other player's in a thread of its own, linked to it
over the same-machine link, as emulators on one computer are. The
link's transfers never leave the server. Another player's emulator runs
no game: it sends its buttons to the server and shows the picture and
plays the sound the server sends back. The game then runs at full speed
whatever the network does; the other players' buttons take effect a
round trip late instead.

The mode is the server's choice (`SetLinkButtonsHost()`,
`src/core/gba/linkButtons.h`); it takes two to four players. Three or
four Game Boys are on a Four Player Adapter ("The Four Player Adapter"
below), two on the cable. In the wx and Qt ports it is the Start Network Link
dialog's "Mode" ("Link protocol" or "Button press"), with player 2's ROM
(by default the game loaded on the server, with the patch applied to it
there) and players 3's and 4's (by default player 2's), saved as
`GBA/LinkButtons`, `GBA/LinkButtonsROM`, `GBA/LinkButtonsROM3` and
`GBA/LinkButtonsROM4`. The client reads the banner's mode and links the
way it says. It needs a game loaded, of either console, for its emulator
to run; the game is not played there, but it is where the player's
battery save comes from and goes back to, so it should be the one the
server runs for that player (see "The battery save").

### The server and its players

The server's emulator does what `InitLink()` with the network link
would, differently: it opens the same-machine link of the same port
(`LINK_CABLE_IPC`, `LINK_RFU_IPC` or `LINK_GAMEBOY_IPC`) as player 1, in
a namespace of its own (`lb` and its process id), and starts a thread
for each other player, and one, the door, for their connections. A
player's thread has an emulator and a link of its own
(`NewButtonsPlayerLink()` and `LinkScope`, `src/core/gba/gbaLink.h`),
and its emulator draws the game's own colours (`Emulator::emuRawPicture`)
and gives its sound, at the client's rate (`Emulator::emuSampleRate`), to
the thread rather than to the sound driver.

#### The Four Player Adapter

The adapter (DMG-07) clocks all the Game Boys on it, which play on the
external clock; `GbFourPlayerAdapter` (`src/core/gba/internal/gbFourPlayer.h`)
has what it sends. On the same-machine link it is in the shared memory,
where `SetLinkGBAdapter()` was called before `InitLink()`, as button press
mode does for more than two Game Boys. Every game runs it by its own
emulated time, a packet at a time: as a packet ends the game leaves its
reply there, and the last one to do so moves the adapter on. A game that
gets to the next packet before that waits. So the games stay within a
packet of each other, and what each receives depends on nothing but what
they sent. A player who leaves takes no more part, and the others see it
gone from the adapter's status, as when its cable is pulled.

Nothing in a ROM's header says whether the game is made for the adapter.
The link dialogs offer three and four players for the games whose title
is in the list of `gbCartData::IsFourPlayerAdapterTitle()`
(`src/core/gb/gbCartData.cpp`), and only two for the others.

#### The start

Each player's thread loads its game. Then the door listens on the link
port, asks the router to forward it as the server would, and takes
connections, up to eight at a time, through the handshake below, which
brings the battery save. A connection that says nothing holds up no
other. A client whose hello is in gets a place: the first free one that
runs the game the client has loaded, whose save is then of use, or else
the first free one. Its number is its place, not the order it came in.

Once every place is taken the players join the same-machine link, in
their order, for it numbers them as they come, and then the clients get
their ready packets and the games start together. The server keeps no
save of any of them.

`ConnectLinkUpdate()` waits for all the players to be in: it says the
port they connect to and how many have until then, and fails if one's
game could not start. From then on the link stays up until the server
closes it, whatever the players do (see "Lost connections").
`CloseLink()` closes player 1's same-machine link, then ends the
session: each player is sent its save, if the game wrote it and it has
not been sent since, and a goodbye, and the threads end.

### Handshake

The banner, the hello and the ready packet, as in the "link" mode, with
these differences. The banner's mode is "buttons", its players is how
many there are besides the server's, 1 to 3, and its player the place
that is free, from 1; the ready packet says which the client got. The
hello has more fields:

| Field    | Type   | Meaning                                                   |
|----------|--------|-----------------------------------------------------------|
| rate     | uint32 | the sample rate the client plays sound at, in Hz          |
| lockstep | uint8  | 1: run a frame only when the client asks (tests), else 0  |
| game     | string | the game loaded on the client (below); empty: none        |
| save     | save   | that game's battery save (below)                          |
| resume   | uint64 | the session the client comes back to; 0: a new player     |

`game` is `GBA ` and the 16 bytes of the ROM at 0xa0 (title and code),
or `GB ` and the 16 bytes at 0x134 (title). The server waits up to 10 s
for the hello to start arriving and 60 s for all of it. The ready packet
has five more:

| Field    | Type   | Meaning                                                  |
|----------|--------|----------------------------------------------------------|
| console  | uint8  | 0 Game Boy Advance, 1 Game Boy                           |
| width    | uint16 | the screen's width: 240, or 160                          |
| height   | uint16 | the screen's height: 160, or 144                         |
| save     | uint8  | 0 no save was sent, 1 the game starts from it, 2 the server runs another game than the client's, or the save does not fit it: the game starts without one |
| session  | uint64 | the session's id, which the client gives as `resume` to come back to it |
| player   | uint8  | the player the client is, 2 to 4 (older builds end before it: 2) |

The ready packet comes when the games start, which is once all the
players are there; a client that waits for the others waits for it.

A client coming back to its session gets the session's `save` again,
and the save as the game has it now (see "The battery save").

The ready packet's resumable field is false: a button press connection
does not resume.

### The battery save

A player's battery save is the client's: it is what the cartridge of the
game loaded there holds. The client sends it in the hello, and the
server puts it in that player's game before the first frame. When the game has
written it, and then left it alone for 30 frames, the server sends it
back, and the client puts it in its own game's cartridge and battery
file; a game that goes on writing it gets it sent at least every 600
frames (10 s) all the same. Only what changed goes: the server keeps the
save as the client has it (from the hello, then as it sent it), sends
nothing when that is the save, and otherwise the delta message, the save
XORed with the client's, whose unchanged bytes are zeros that deflate to
next to nothing (the save message, the whole save, only when the sizes
differ). The server also sends it when the session ends, if a write has
not been sent yet; a client that leaves waits up to 3 s for that. If the
connection is lost, the server sends what changed when the client comes
back, against the save its new hello brought.

A client that quits (File > Exit, a quit signal, the session ending)
or loads another game ends the session first, so that the last save
reaches its battery file: the frontends close the link before they write
the battery as the game is unloaded.

Once the link is closed, the client restarts its game if a save came
back: the game's memory is from before the session, and saving from it
would undo what happened there.

The server sends nothing back unless the ready packet's `save` was 1. A
client that loads another game during the session leaves.

On the wire a save is

| Field      | Type   | Meaning                                              |
|------------|--------|------------------------------------------------------|
| size       | uint32 | its size, at most 1 MiB; 0: none                     |
| compressed | uint32 | the size of the bytes that follow                    |
| data       | bytes  | the battery file's contents, compressed with zlib    |

A Game Boy Advance save's size tells what it is kept in: 512 or 8192
bytes EEPROM, 32768 SRAM, 65536 or 131072 flash. A Game Boy save is the
cartridge's RAM, then its clock if it has one.

### Messages

After the ready packet, each side sends SFML packets (a big-endian
uint32 length, then the fields), each starting with a uint8 type.

The client sends:

| Type | Name    | Fields                  | Meaning                               |
|------|---------|-------------------------|---------------------------------------|
| 1    | buttons | uint32 buttons          | the buttons held from now on          |
| 2    | step    | uint32 buttons          | lockstep: run one frame with them     |
| 3    | peek    | uint32 address, uint16 n| read n (at most 4096) bytes of memory |
| 4    | quit    |                         | the client is leaving                 |
| 5    | resend save |                     | a save could not be read: send all of it (a server of an older build does not) |

The buttons are the console's ten, in KEYINPUT's order (A, B, Select,
Start, Right, Left, Up, Down, R, L; set means held), for either console.
A client sends them when they change.

The server sends:

| Type | Name       | Fields                                  |
|------|------------|-----------------------------------------|
| 1    | frame      | uint32 number, uint8 encoding, uint32 picture bytes, uint32 sound bytes, then the picture and the sound |
| 2    | peek reply | uint32 address, uint16 n, then n bytes  |
| 3    | goodbye    | string why                              |
| 4    | save       | save: the battery save, as the game wrote it |
| 5    | save delta | save: the battery save XORed with the client's |
| 6    | paused     | uint8: 1 the games are paused for another player who is gone, 0 they go on |

A client shows the last picture again for a frame it cannot read. For a
save it cannot read it asks for the whole of it, and leaves out the save
deltas that come before that, which are changes to a save it does not
have.

Without lockstep the server runs each player's game at the console's own
rate, 59.73 frames a second, with the buttons last received, and sends
a frame after each. With lockstep it runs one frame for each step and
sends it. A peek reads the game's work RAM, internal RAM and I/O
registers, and the save memory (Game Boy Advance: 0x02000000-0x0203ffff,
0x03000000-0x03007fff, 0x04000000-0x040003ff, and SRAM or flash from
0x0e000000; Game Boy: high RAM 0xff80-0xfffe, cartridge RAM
0xa000-0xbfff and work RAM 0xc000-0xdfff, with the bank above the
address's low 16 bits, as the tests' scripts write it); n is 0 in the
reply for anything else. Peeks are for the tests.

A step and its frame are a round trip, and so is a peek: across the
world a lockstep session ran two or three frames a second. But a player
presses nothing most of the time, and a test that waits looks at the
same memory every frame, so the client (`LinkButtonsClientStep()`) does
not wait to be asked. It sends every step with the peeks made after the
frame before, whose answers then come with the frame. And while no
button is held and a step's round trip takes 50 ms or more, it sends the
steps of the frames to come as well, as many as the round trip has
frames (32 at most), each with those peeks. When a button is pressed, or
other memory is read, the frames on their way run first, as they were
sent: the press comes a round trip late, as it does for a player who
sees the picture that late. Steps with a button held are not sent ahead,
so a press lasts the frames it was given. The server needs nothing for
this: it takes the messages in order, as before. Emerald's trade over
150 ms each way takes six minutes this way, and at 40 ms three, where it
took ten.

A frame's picture, encoding 1, is the screen's width x height pixels,
row by row from the top left, each the console's own 16-bit colour
(BGR555, little-endian), XORed with the same pixel of the frame before
(zero before the first frame) and compressed with zlib's `compress2()`
at level 1. The client maps the colours through its own colour
settings. The sound is that frame's samples, 16-bit stereo,
little-endian, at the client's rate. The server drops a frame, picture
and sound, while more than 512 KiB it sent are not yet taken by the
connection, rather than fall further behind.

The client shows one frame for each frame of its own. When none has
come it waits for one up to 12 ms, then shows the last picture again;
when more than it keeps are waiting, it shows the newest of those over
and plays the sound of the ones it leaves out.

How many it keeps follows the player's buttons (`linkPlayout.h`,
`SetLinkButtonsClientBuffer()`). The frames come unevenly over a real
network: a path that holds everything for 50 ms twice a second gives
three pictures shown twice and then three frames at once, of which a
client that keeps one waiting has to leave two out, every time. Kept
waiting, the three would have covered the next hold; and a frame kept is
a frame's delay between a press and what the game shows for it. But a
player presses nothing most of the time. So while the buttons rest the
client keeps as many frames as the arrivals fell behind its own frames
by in the last four seconds (frames counted against frames, no clocks),
up to four, and for 0.7 s from every change of the buttons it keeps one,
as it would without any of this: the picture is even while the player
watches, and a press is answered as soon as it can be. Frames are never
waited for to fill the buffer: a late frame, which repeats a picture
either way, is what leaves one more waiting. On an even path it keeps
nothing more.

Over a path of 110 ms each way with 25 ms of jitter and an 80 ms hold
every 0.7 s, in thirty seconds with the buttons at rest: 135 pictures
shown twice and 127 frames left out without it, 17 and 5 with it; with
a press every 1.6 s, 171 and 162 against 84 and 75.

The sound of the frames taken is played a frame's worth for each frame,
resampled by up to a sixteenth faster or slower to stay with the
picture, so the frames left out are heard, quickly, instead of cut.
`VBAM_LINK_BUTTONS_BUFFER` in the environment sets the most frames kept
(0 to 8; 0 is the client as it was).

### Lost connections

A lost connection does not end a button press session; only the
server's or the client's user does, by closing the link (or quitting,
or loading another game).

The client takes the connection for lost when a send or receive on it
fails, when it reads the end of it or a goodbye, or, without lockstep,
when nothing has come from the server for 5 s: the server sends a
frame every frame, and while the games are paused for another player,
one a second, the last picture again without sound. It then reconnects as a "link" mode client does
("Starting over", below: paced by 500 ms, for as long as it takes),
with its game not running and the last picture on the screen (so all
the emulators wait), and says the session's id in its hello. A client
that loads another game sends a quit and closes the link instead.

The server keeps listening on the link port for the whole session.
While any player is gone all the games are paused: the server's frontend
runs no frames, as while a "link" mode session resumes
(`IsLinkResuming()` is true; it says "The other player is gone; the game
is paused until a player connects...", with the player's number when
there are more than two), and the players' threads run none once the
server's game has stopped. The clients still there are told with the
paused message. Until the server's game has stopped, the others run on,
the one that is gone with no buttons held: the server's game may be in
the middle of a frame that waits on them over the same-machine link. One
of theirs may be in the middle of such a frame when the server's stops,
for as long as the pause lasts, so a thread serves its connection from
within that wait too.
A newcomer goes through the handshake; then

- if its hello's `resume` is the session's id, which each player has its
  own of, it is the player coming back: its connection takes the place
  of the old one, whether or not the server had noticed the old one go,
  and once no other is gone the games go on from where they were;
- if a place is free, it is a new player, with a new session id: that
  place's game restarts (as from the reset button) with the new player's
  save, or with a blank one if the save is not for this game. The other
  games go on, as consoles do when one of them is switched off and on;
- otherwise its connection is closed.

A quit from the player ends the player's part in the session (the save
and a goodbye go back, as when the server closes the link): the next
connection is a new player.

## Reconnect and resume

A lost connection does not end a session. Either the stream is resumed,
and the games never see the drop, or the session starts over, and the
games run unlinked until the players are back. Both go on until the
user closes the link.

A side notices a lost connection when a send or receive on it fails, or
it reads the end of it. The client also reads its connection once a
frame when nothing else does, so a drop between transfers is noticed.
The server may not notice at all; it takes a returning player whenever
one connects.

### Resuming

On a resumable connection the side that notices the loss suspends the
stream. The frontends stop running frames while any stream of the
session is suspended (`IsLinkResuming()`), and a transfer caught in the
middle waits up to 10 s (`kLinkResumeWaitMs`) for the resume.

What a suspended client had already received is handled first: whole
frames are taken, and a goodbye among them ends the session. Then the
client resumes:

1. It connects to the server again, paced by 500 ms
   (`kConnectRetryMs`).
2. It reads the server's banner. If the banner fails the checks of the
   handshake (other than the player number, which is 0) or its session
   id is not the client's, the session starts over.
3. It sends a hello with the session's id, its player number and the
   number of bytes of the session it has received.
4. It reads the server's answer (below). If it says the session cannot
   be resumed, or the client no longer holds the bytes the server is
   missing, the session starts over.
5. It sends again, on the new connection, every byte of the session
   past the count the server gave, and the stream goes on.

If the connection fails, or a step waits more than 5 s
(`kResumeStepMs`), the client starts again at step 1.

The server looks at its listening port for a newcomer twice a second
while all is well, and at every poll while a player is suspended or a
newcomer is being handled. A newcomer gets a banner with player number
0, and the server waits up to 5 s (`kHelloMs`) for its hello. It
resumes the player when the hello has the right magic, the session's
id (not 0), a player number from 1 to `numslaves`, and a received count
the server can still replay from: it sends the answer, puts the new
connection in place of the player's old one (whether or not it had
noticed the drop), and sends every byte past the player's count.

The resume answer (server to client):

| Field | Type   | Meaning                                                 |
|-------|--------|---------------------------------------------------------|
| magic | uint32 | 0x56424d32 (`link_banner::kHelloMagic`)                 |
| ok    | bool   | true: the session is resumed                            |
| rx    | uint64 | when ok, the bytes received from this player; else 0    |

When ok, `rx` is how many bytes of the session stream the server has
received from the player.

Neither the banner, the hello nor the answer is part of the session
stream: the counts go on from where they were. A side can replay from a
count when it is no more than what it has sent and no less than the
oldest byte it still holds.

A newcomer whose hello does not resume the session has its connection
closed, after an answer with ok false if the hello had the right magic
and a session id other than 0. If, then, any player's stream is suspended
or its connection is closed, the session starts over. A new player that
gets a banner with player number 0 sends a hello with session id 0, so
that the server knows to start over, and tries again.

A newcomer whose connection breaks, or whose 5 s run out, before its
hello is in changes nothing: it may be a player resuming on a path that
broke again, and it tries again.

A session not resumed within 60 s (`kResumeGiveUpMs`) starts over.

### Starting over

When the session cannot be resumed, the connection was not resumable,
or a side read a goodbye:

1. Each side sends a goodbye on every connection still up, and closes
   it (with the 250 ms linger of the goodbye).
2. The server picks a new session id and takes players again through
   the handshake, from player 1. It does not keep the old numbering: a
   player gets the number of the order it connects in.
3. Each client connects again, paced by 500 ms, and goes through the
   handshake. A server that turns it away (it has not yet seen the
   drop, and answers with a banner of player 0) is tried again.

The games run unlinked meanwhile.

## Versioning

Both ends must speak the same protocol version. A client refuses a
server with another version and says which. The server makes a
connection whose hello has another version not resumable, but does not
refuse it.

Any change to what goes on the wire, in the handshake, the resume, or
any port's session stream, needs a new protocol version
(`link_banner::kVersion`). The banner's first five fields, name, version,
mode, port and build, keep their types and places in every version, so
that a client of any version can read who the server is and say why it
cannot link with it.

The versions so far:

- Version 1: the server's first packet was the player number (uint16),
  the number of players (uint16), the hello magic, the version (uint32,
  1) and the session id, and the client answered with the hello. Builds
  before version 1 sent only the two numbers and said no hello, which
  is what the server's 5-second wait for a hello is for.
- Version 2: the banner replaces the server's first packet, the server
  requires the hello's version to match for a resumable connection,
  and the ready packet says whether the connection is resumable.
- Version 3: in button press mode the client's hello brings player 2's
  game and battery save, the ready packet says what became of it, and
  the save message sends it back. Later builds add the hello's `resume`
  and the ready packet's `session` at their ends, which builds without
  them do not read: with either end lacking them, a client that comes
  back is a new player.
- Version 4: in button press mode the server sends a changed battery
  save as the delta message, which a version 3 client does not know;
  the banner's mode may be "rollback". Later builds send the link
  protocol's session bytes as datagrams too ("Datagrams"), which a peer
  without them never sees: it neither binds nor sends on the UDP port.
  Since then button press mode takes up to four players: the ready
  packet ends with the player's number, and there is the paused message,
  which older clients pass over; they can take any place.
- Version 5: the GBA link cable carries normal mode, which a version 4
  client has no frame for, and the rollback link a message for it.
