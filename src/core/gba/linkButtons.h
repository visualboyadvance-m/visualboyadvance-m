#ifndef VBAM_CORE_GBA_LINKBUTTONS_H_
#define VBAM_CORE_GBA_LINKBUTTONS_H_

#if defined(NO_LINK)
#error "This file should not be included with NO_LINK."
#endif  // defined(NO_LINK)

#include <cstddef>
#include <cstdint>
#include <string>

class Emulator;

// Button press link mode (doc/link-protocol.md, "Button press mode").
//
// In the network link's usual mode, "link", each player's game runs on the
// player's own computer and the link's transfers cross the network, so every
// transfer waits on the network. In button press mode the server runs all
// the games: its own, and each other player's (one to three of them, one on
// the Game Boy's cable) in a thread of its own, linked as emulators on one
// computer are. Another player's emulator runs no game: it sends the server its game's battery save when it connects,
// then its buttons, and shows the picture and plays the sound the server
// sends back. The server also sends the save back whenever the game writes
// it: it stays the player's own. The link then
// never waits on the network, whatever the game does; the other player's
// buttons arrive a round trip late instead.
//
// The server chooses the mode. A client reads it from the server's banner
// and follows it: nothing to set up on the client.

// The server's side: what the other players run. How many there are is
// EnableLinkServer()'s.
struct LinkButtonsHostConfig {
    std::string rom;    // player 2's game
    std::string patch;  // a patch to apply to it; empty: none
    std::string bios;   // a GBA BIOS to boot the games with; empty: none
    // Players 3's and 4's game; no rom: player 2's, with its patch.
    struct Game {
        std::string rom;
        std::string patch;
    };
    Game more[2];
};

// A server's network link runs in button press mode with a config, and in
// link mode with nullptr (the default). Takes effect at the next InitLink.
void SetLinkButtonsHost(const LinkButtonsHostConfig* config);

// A server's link stays up until it is closed: a player who leaves or loses
// the connection can come back, or another can take its place; all the
// games are paused meanwhile (IsLinkResuming()). True while any is connected.
bool LinkButtonsServerPlayerConnected();

// The client's side: true while connected to a button press server. The
// game the frontend has loaded does not run then; the cores' emuMain hands
// each frame to LinkButtonsClientFrame instead, which draws the server's into
// the calling emulator's picture, in its layout (gb: the Game Boy's).
bool LinkButtonsClientActive();
void LinkButtonsClientFrame(Emulator& emu, bool gb);

// The frames reach the client unevenly over a real network. It keeps up to
// `frames` of them waiting (0 to 8; 4 unless set, 0: none) while the
// player's buttons rest, as many as the arrivals have been late by, so that
// a late frame does not show the last picture again and the bunch after it
// is not skipped; from a change of the buttons on, for most of a second, it
// keeps no more than with 0: what the game shows for a press is shown as
// soon as it ever was. The sound stays with the picture, played a little
// faster or slower.
void SetLinkButtonsClientBuffer(int frames);
// A connected client's playout: frames shown, pictures shown again for
// want of a frame, frames skipped, and the frames it keeps now.
struct LinkButtonsClientStats {
    int64_t shown;
    int64_t repeats;
    int64_t skipped;
    int kept;
};
bool GetLinkButtonsClientStats(LinkButtonsClientStats* stats);

// A client that loses the connection reconnects, paced, until the link is
// closed (or another game is loaded); the last picture stays on the screen
// meanwhile.
//
// For tests: a client that sets lockstep before it connects has the server
// run the game a frame at a time, when it asks (LinkButtonsClientStep), and
// can read the game's memory (LinkButtonsClientPeek). Both return false when
// the connection is gone.
void SetLinkButtonsClientLockstep(bool lockstep);
bool LinkButtonsClientStep(Emulator& emu, uint32_t keys);
bool LinkButtonsClientPeek(uint32_t address, uint16_t length, uint8_t* out);
// Where a lockstep client is, for a test's failure message.
std::string LinkButtonsClientState();
// The session the server gave (0: none), and the connection cut as a
// network would, with nothing said: CheckLinkConnection() then reconnects.
uint64_t LinkButtonsClientSession();
void LinkButtonsClientDropConnection();

#endif  // VBAM_CORE_GBA_LINKBUTTONS_H_
