#ifndef VBAM_CORE_GBA_INTERNAL_LINKBANNER_H_
#define VBAM_CORE_GBA_INTERNAL_LINKBANNER_H_

#if defined(NO_LINK)
#error "This file should not be included with NO_LINK."
#endif  // defined(NO_LINK)

#include <cstdint>
#include <string>

#include "../../../../third_party/sfml/include/SFML/Network.hpp"

#include "core/base/version.h"

// The banner: the first packet a server sends on every connection, a
// newcomer's included (doc/link-protocol.md). It names the protocol, its
// version, the mode the server links in and what it links, and the server's
// build, then the player's place: its number (0 to a newcomer, which is not a
// place in the session), how many players join the server, and the session's
// id. Both ends must speak the same version: a client that reads another
// refuses the connection, and says which. Before version 2 there was no
// banner and the packet began with the numbers, which a client of either
// kind reads as a bad answer.
//
// The link server (gbaLink.cpp) and a button press server's player 2
// (linkButtons.cpp) both send it.
namespace link_banner {

inline constexpr char kName[] = "VBA-M link";
inline constexpr uint32_t kVersion = 4;

// The hello a client answers the banner with: the magic, the version, then
// what it has of a session to resume (doc/link-protocol.md).
inline constexpr uint32_t kHelloMagic = 0x56424d32; // "VBM2"

// The modes a server links in: "link", each player's game on its own machine
// with the link's transfers on the network; "buttons", both games on the
// server, the other player sending buttons and receiving the picture and
// sound (linkButtons.h).
inline constexpr char kModeLink[] = "link";
inline constexpr char kModeButtons[] = "buttons";
// "rollback2": each player's game on its own machine, each running on
// without waiting for the others' transfers (doc/link-rollback.md). The
// number is the version of what the sides then tell each other.
inline constexpr char kModeRollback[] = "rollback2";

// What the server links: the game's link port as it does it.
enum Port : uint8_t {
    kCable = 0,
    kWireless = 1,
    kGameBoy = 2,
};

struct Banner {
    uint32_t version = 0;
    std::string mode;
    uint8_t port = 0;
    std::string build;
    uint16_t id = 0;
    uint16_t numslaves = 0;
    uint64_t session = 0;
};

inline void Write(sf::Packet& packet, const char* mode, uint8_t port, uint16_t id,
    uint16_t numslaves, uint64_t session)
{
    packet << std::string(kName) << kVersion << std::string(mode) << port << kVbamVersion
           << id << numslaves << session;
}

}  // namespace link_banner

#endif  // VBAM_CORE_GBA_INTERNAL_LINKBANNER_H_
