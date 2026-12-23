#ifndef VBAM_CORE_GBA_LINKUPNP_H_
#define VBAM_CORE_GBA_LINKUPNP_H_

// UPnP port mapping for the network link server, and the router's external
// address for the link dialogs, on the vendored miniupnpc
// (third_party/miniupnpc, ENABLE_UPNP -> VBAM_ENABLE_UPNP).
//
// When a socket link server starts listening, the link calls
// OnServerListening(); a worker thread finds the router (the Internet
// Gateway Device) over SSDP and asks it to forward TCP and UDP IP_LINK_PORT to this
// host for a day's lease, renewed every 12 hours while the server runs
// (and at once after the computer wakes past a renewal). OnServerClosed()
// has the worker remove the mapping, and Shutdown() waits for that at exit.
// None of it blocks the caller: discovery takes a couple of seconds and a
// router can take longer to answer, so the link handshake never waits for
// it. The result is reported once per server through systemScreenMessage(),
// from DeliverMessages() on the thread that runs the link
// (CheckLinkConnection()), never from the worker.
//
// A server bound to a loopback address is never mapped: that is how the link
// tests run, and they must not touch the network beyond 127.0.0.1.
//
// Without VBAM_ENABLE_UPNP the same functions exist and do nothing (the
// address helpers still work).

#include <cstdint>
#include <functional>
#include <string>

namespace link_upnp {

// What an IPv4 address in dotted-quad form is, as far as being reachable
// from the internet goes.
enum class AddressKind {
    kInvalid,    // not a dotted-quad IPv4 address
    kPublic,     // globally routable
    kPrivate,    // RFC 1918: 10/8, 172.16/12, 192.168/16
    kSharedCgn,  // RFC 6598 carrier-grade NAT: 100.64/10
    kLoopback,   // 127/8
    kLinkLocal,  // 169.254/16
    kReserved,   // any other special-purpose block (0/8, multicast, ...)
};

AddressKind ClassifyIPv4(const std::string& address);

// True for an address other hosts on the internet can connect to.
inline bool IsPublic(AddressKind kind) {
    return kind == AddressKind::kPublic;
}

// True when `host` names this machine's loopback interface ("localhost",
// 127.x.x.x, "::1"), the bind address the link tests use.
bool IsLoopbackHost(const std::string& host);

// True when this build has UPnP (VBAM_ENABLE_UPNP).
bool Compiled();

// The user's "GBA/LinkUPnP" option; the frontends set it before starting a
// link. Defaults to true.
void SetEnabled(bool enabled);
bool Enabled();

// Whether a server bound to `bind_address` ("*" for every interface) would
// be mapped with UPnP `enabled`: never in a build without UPnP, never on
// loopback.
bool ShouldMapPort(bool enabled, const std::string& bind_address);

// The link server is listening on TCP `port` at `bind_address`. Starts the
// mapping in the background when ShouldMapPort(Enabled(), bind_address).
// Returns whether it did.
bool OnServerListening(uint16_t port, const std::string& bind_address);

// The link server stopped: the mapping it made, if any, is removed in the
// background. Safe to call when nothing was mapped.
void OnServerClosed();

// Hands queued results to systemScreenMessage(). Called by the link on the
// thread that runs it; cheap when there is nothing to say.
void DeliverMessages();

// Number of mapping workers that have not finished (for the tests).
int ActiveSessions();

// Called once at exit, after CloseLink(): stops the workers, waits up to
// `timeout_ms` for them to remove their mappings, and stops calling the
// callbacks of QueryExternalAddressAsync(). Later calls start nothing.
void Shutdown(int timeout_ms = 3000);

// Looks up the router's external address over UPnP on a worker thread and
// calls `done` from that thread with it ("" when there is no router or UPnP
// is off or not compiled in). An address already learned by a running
// mapping is reused. Not called at all after Shutdown().
void QueryExternalAddressAsync(std::function<void(const std::string&)> done);

}  // namespace link_upnp

#endif  // VBAM_CORE_GBA_LINKUPNP_H_
