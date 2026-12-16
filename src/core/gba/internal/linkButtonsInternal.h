#ifndef VBAM_CORE_GBA_INTERNAL_LINKBUTTONSINTERNAL_H_
#define VBAM_CORE_GBA_INTERNAL_LINKBUTTONSINTERNAL_H_

#if defined(NO_LINK)
#error "This file should not be included with NO_LINK."
#endif  // defined(NO_LINK)

#include <cstddef>
#include <cstdint>

#include "core/gba/gbaLink.h"

namespace sf {
class Packet;
class TcpSocket;
}  // namespace sf

// Button press mode between gbaLink.cpp, linkButtons.cpp and the helper
// (vbam-link-host); the wire format is in doc/link-protocol.md.
namespace link_buttons {

// The client's hello, after the link hello's fields: the sample rate it
// plays sound at (uint32) and whether it runs in lockstep (uint8, tests).
// The server's ready packet, after the link ready packet's two bools: the
// console (uint8, a Platform), and the screen's width and height (uint16).

enum Platform : uint8_t {
    kGba = 0,
    kGb = 1,
};

// Server to client.
enum ServerMessage : uint8_t {
    // uint32 frame number, uint8 encoding, uint32 picture bytes, uint32
    // sound bytes, then the picture and the sound.
    kFrame = 1,
    // uint32 address, uint16 length, then the bytes (none if the address
    // is not the game's memory).
    kPeekReply = 2,
    // string why: the server is closing the connection.
    kGoodbye = 3,
};

// Client to server.
enum ClientMessage : uint8_t {
    // uint32 buttons: the buttons held from now on.
    kButtons = 1,
    // uint32 buttons: lockstep only, run one frame with them.
    kStep = 2,
    // uint32 address, uint16 length: read the game's memory.
    kPeek = 3,
    // The client is closing the connection.
    kQuit = 4,
};

// How a frame's picture is sent: width x height 16-bit colours (the
// consoles' own, BGR555), little-endian, row by row, XORed with the frame
// before (zeros before the first) and deflated (zlib).
enum Encoding : uint8_t {
    kDeltaDeflate = 1,
};

// The buttons the client sends: the console's ten.
inline constexpr uint32_t kButtonMask = 0x3ff;

// A peek reads at most this much.
inline constexpr uint16_t kMaxPeek = 4096;

}  // namespace link_buttons

// The client (linkButtons.cpp).
void LinkButtonsClientHello(sf::Packet& hello);
bool LinkButtonsClientBegin(sf::TcpSocket* socket, sf::Packet& ready, char* message, size_t size);
void LinkButtonsClientEnd();
// Per frame: false once the server is gone (with a message on the screen).
bool LinkButtonsClientPoll();

// The server (linkButtons.cpp): InitLink starts the IPC link in the
// network mode's place, then the helper.
bool LinkButtonsServerEnabled();
LinkMode LinkButtonsIpcMode(LinkMode network_mode);
ConnectionState LinkButtonsServerStart(LinkMode network_mode);
bool LinkButtonsServerPending();
ConnectionState LinkButtonsServerUpdate(char* message, size_t size);
// Per frame: false once the helper is gone (with a message on the screen).
bool LinkButtonsServerPoll();
void LinkButtonsServerStop();

// gbaLink.cpp: the IPC objects' namespace; nullptr goes back to the
// environment's (VBAM_LINK_NAMESPACE). Only between sessions.
void SetLinkNamespace(const char* name);
const char* GetLinkNamespace();

#endif  // VBAM_CORE_GBA_INTERNAL_LINKBUTTONSINTERNAL_H_
