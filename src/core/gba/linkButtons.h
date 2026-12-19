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
// transfer waits on the network. In button press mode the server runs both
// games: its own, and the other player's in a thread of its own, linked to
// it as two emulators on one computer are. The other player's emulator runs
// no game: it sends the server its game's battery save when it connects,
// then its buttons, and shows the picture and plays the sound the server
// sends back. The server also sends the save back whenever the game writes
// it: it stays the player's own. The link then
// never waits on the network, whatever the game does; the other player's
// buttons arrive a round trip late instead.
//
// The server chooses the mode. A client reads it from the server's banner
// and follows it: nothing to set up on the client.

// The server's side: what player 2 runs.
struct LinkButtonsHostConfig {
    std::string rom;    // the other player's game
    std::string patch;  // a patch to apply to it; empty: none
    std::string bios;   // a GBA BIOS to boot it with; empty: none
};

// A server's network link runs in button press mode with a config, and in
// link mode with nullptr (the default). Takes effect at the next InitLink.
void SetLinkButtonsHost(const LinkButtonsHostConfig* config);

// The client's side: true while connected to a button press server. The
// game the frontend has loaded does not run then; the cores' emuMain hands
// each frame to LinkButtonsClientFrame instead, which draws the server's into
// the calling emulator's picture, in its layout (gb: the Game Boy's).
bool LinkButtonsClientActive();
void LinkButtonsClientFrame(Emulator& emu, bool gb);

// For tests: a client that sets lockstep before it connects has the server
// run the game a frame at a time, when it asks (LinkButtonsClientStep), and
// can read the game's memory (LinkButtonsClientPeek). Both return false when
// the connection is gone.
void SetLinkButtonsClientLockstep(bool lockstep);
bool LinkButtonsClientStep(Emulator& emu, uint32_t keys);
bool LinkButtonsClientPeek(uint32_t address, uint16_t length, uint8_t* out);

#endif  // VBAM_CORE_GBA_LINKBUTTONS_H_
