#ifndef VBAM_CORE_GBA_INTERNAL_LINKBUTTONSINTERNAL_H_
#define VBAM_CORE_GBA_INTERNAL_LINKBUTTONSINTERNAL_H_

#if defined(NO_LINK)
#error "This file should not be included with NO_LINK."
#endif  // defined(NO_LINK)

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "core/gba/gbaLink.h"

namespace sf {
class Packet;
class TcpSocket;
}  // namespace sf
class GB;
class GBA;

// Button press mode between gbaLink.cpp and linkButtons.cpp; the wire format
// is in doc/link-protocol.md.
namespace link_buttons {

// The client's hello, after the link hello's fields: the sample rate it
// plays sound at (uint32), whether it runs in lockstep (uint8, tests), the
// game it has loaded (string, GameId()), that game's battery save
// (WriteSave()) and the session it comes back to (uint64; 0: none).
// The server's ready packet, after the link ready packet's two bools: the
// console (uint8, a Platform), the screen's width and height (uint16), what
// became of the save (uint8, a SaveUse), the session (uint64) and the
// player's number (uint8, 2 to 4).

enum Platform : uint8_t {
    kGba = 0,
    kGb = 1,
};

// What the server did with the save in the hello.
enum SaveUse : uint8_t {
    // The client sent none: its game has no battery.
    kSaveNone = 0,
    // The server's game started from it, and sends it back as it changes.
    kSaveUsed = 1,
    // The server runs another game than the client has loaded, or the save
    // does not fit it: that game started without one.
    kSaveOtherGame = 2,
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
    // The battery save (WriteSave()), after the game wrote it.
    kSave = 4,
    // The same as an XOR with the save the client has (the one its hello
    // sent, as every kSave and kSaveDelta since changed it), WriteSave()d:
    // the bytes the game did not change are zeros, which deflate to next to
    // nothing. Sent instead of kSave when the sizes match.
    kSaveDelta = 5,
    // uint8: 1, the games wait, as another player is gone; 0, they go on.
    kPaused = 6,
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
    // A save the server sent could not be read: send all of it (kSave).
    kResendSave = 5,
};

// How a frame's picture is sent: width x height 16-bit colours (the
// consoles' own, BGR555), little-endian, row by row, XORed with the frame
// before (zeros before the first) and deflated (zlib).
enum Encoding : uint8_t {
    kDeltaDeflate = 1,
};

// The buttons the client sends: the console's ten.
constexpr uint32_t kButtonMask = 0x3ff;

// A peek reads at most this much.
constexpr uint16_t kMaxPeek = 4096;

// While a game keeps writing its battery save, the server sends it at least
// this often (ten seconds): it otherwise waits for the writes to stop.
constexpr int kSaveEveryFrames = 600;

// More than any cartridge's battery save and clock.
constexpr uint32_t kMaxSave = 1024 * 1024;

// The loaded game, by its console and its ROM header's title (and code):
// empty with none. Of the emulators given (one of them, or both, null).
std::string GameId(GB* gb, GBA* gba);

// The loaded game's battery save, as its battery file holds it: empty for a
// game without one.
std::vector<uint8_t> GetBattery(GB* gb, GBA* gba);
// false, and nothing changed, if it is not a save for the loaded game. With
// in_use, the save is one the game has been using, which the cores' battery
// writer needs to know to write EEPROM.
bool SetBattery(GB* gb, GBA* gba, const std::vector<uint8_t>& battery, bool in_use);

// A save in a packet: its size (uint32), its compressed size (uint32), and
// its bytes, deflated (zlib).
void WriteSave(sf::Packet& packet, const std::vector<uint8_t>& battery);
bool ReadSave(sf::Packet& packet, std::vector<uint8_t>& battery);

}  // namespace link_buttons

// The client (linkButtons.cpp).
// The emulators its game is loaded in, from InitLink(): the client sends that
// game's battery save, and puts what comes back into it.
void LinkButtonsClientSetGame(GB* gb, GBA* gba);
void LinkButtonsClientHello(sf::Packet& hello);
bool LinkButtonsClientBegin(sf::TcpSocket* socket, sf::Packet& ready, char* message, size_t size);
void LinkButtonsClientEnd();
// After the link is closed: restarts the client's own game if the session
// changed its save, so that the game does not write the older one back.
void LinkButtonsClientRestartGame();
// Per frame: false once the server is gone (with a message on the screen).
bool LinkButtonsClientPoll();
// After the poll said the connection is gone: whether to reconnect, rather
// than close the link.
bool LinkButtonsClientReconnects();

// The server (linkButtons.cpp): InitLink starts the same-machine link in the
// network mode's place, then a thread for each of the other players (1 to 3).
bool LinkButtonsServerEnabled();
LinkMode LinkButtonsIpcMode(LinkMode network_mode);
ConnectionState LinkButtonsServerStart(LinkMode network_mode, int players);
bool LinkButtonsServerPending();
ConnectionState LinkButtonsServerUpdate(char* message, size_t size);
// Per frame: false once the session has failed (with a message on the
// screen).
bool LinkButtonsServerPoll();
// A player is gone and the server waits for one: the server's game holds, as
// while a link session resumes (IsLinkResuming()). Asked between the
// server's frames: the other players' games, which ran on until then for a
// frame of the server's that waited on them, stop too.
bool LinkButtonsServerWaiting();
void LinkButtonsServerStop();

// gbaLink.cpp: a link for another player's thread (LinkScope), which leaves the
// session to player 1's link.
Link* NewButtonsPlayerLink();

// gbaLink.cpp: called now and then, on the game's thread, while the calling
// thread's same-machine link holds its game in the middle of a frame for
// another player's; empty: nothing.
void SetLinkWaitHook(std::function<void()> hook);

// gbaLink.cpp: the IPC objects' namespace; nullptr goes back to the
// environment's (VBAM_LINK_NAMESPACE). Only between sessions.
void SetLinkNamespace(const char* name);
const char* GetLinkNamespace();

#endif  // VBAM_CORE_GBA_INTERNAL_LINKBUTTONSINTERNAL_H_
