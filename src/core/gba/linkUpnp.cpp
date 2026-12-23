#include "core/gba/linkUpnp.h"

#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

#if defined(VBAM_ENABLE_UPNP)
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <thread>

#if defined(_WIN32)
#include <winsock2.h>
#endif

#include <miniupnpc.h>
#include <upnpcommands.h>
#include <upnperrors.h>

#if defined(__has_include)
#if __has_include(<libintl.h>)
#define VBAM_UPNP_HAVE_LIBINTL 1
#endif
#else
#define VBAM_UPNP_HAVE_LIBINTL 1
#endif

#if defined(VBAM_UPNP_HAVE_LIBINTL)
#include <libintl.h>
#else
#define gettext(x) (x)
#endif
#define _(x) gettext(x)

#include "core/base/system.h"
#endif  // VBAM_ENABLE_UPNP

namespace link_upnp {

namespace {

// Parses a strict dotted quad ("a.b.c.d", each 0-255, decimal, no spaces).
bool ParseIPv4(const std::string& text, uint32_t* out) {
    uint32_t value = 0;
    int octets = 0;
    size_t i = 0;

    while (octets < 4) {
        if (i >= text.size() || text[i] < '0' || text[i] > '9')
            return false;

        unsigned octet = 0;
        size_t digits = 0;
        while (i < text.size() && text[i] >= '0' && text[i] <= '9') {
            octet = octet * 10 + (unsigned)(text[i] - '0');
            if (++digits > 3 || octet > 255)
                return false;
            i++;
        }

        value = (value << 8) | octet;
        octets++;

        if (octets < 4) {
            if (i >= text.size() || text[i] != '.')
                return false;
            i++;
        }
    }

    if (i != text.size())
        return false;

    *out = value;
    return true;
}

constexpr uint32_t Ip(uint32_t a, uint32_t b, uint32_t c, uint32_t d) {
    return (a << 24) | (b << 16) | (c << 8) | d;
}

bool InBlock(uint32_t addr, uint32_t block, int prefix) {
    const uint32_t mask = prefix == 0 ? 0 : 0xffffffffu << (32 - prefix);
    return (addr & mask) == (block & mask);
}

}  // namespace

AddressKind ClassifyIPv4(const std::string& address) {
    uint32_t a = 0;
    if (!ParseIPv4(address, &a))
        return AddressKind::kInvalid;

    if (InBlock(a, Ip(10, 0, 0, 0), 8) || InBlock(a, Ip(172, 16, 0, 0), 12) ||
        InBlock(a, Ip(192, 168, 0, 0), 16))
        return AddressKind::kPrivate;
    if (InBlock(a, Ip(100, 64, 0, 0), 10))
        return AddressKind::kSharedCgn;
    if (InBlock(a, Ip(127, 0, 0, 0), 8))
        return AddressKind::kLoopback;
    if (InBlock(a, Ip(169, 254, 0, 0), 16))
        return AddressKind::kLinkLocal;

    // The other special-purpose blocks no internet host can reach this
    // computer at (RFC 6890): "this network", IETF protocol assignments, the
    // documentation and benchmarking ranges, multicast and the reserved 240/4
    // (with the limited broadcast address).
    static const struct {
        uint32_t block;
        int prefix;
    } kReserved[] = {
        {Ip(0, 0, 0, 0), 8},     {Ip(192, 0, 0, 0), 24},    {Ip(192, 0, 2, 0), 24},
        {Ip(198, 18, 0, 0), 15}, {Ip(198, 51, 100, 0), 24}, {Ip(203, 0, 113, 0), 24},
        {Ip(224, 0, 0, 0), 4},   {Ip(240, 0, 0, 0), 4},
    };
    for (const auto& r : kReserved) {
        if (InBlock(a, r.block, r.prefix))
            return AddressKind::kReserved;
    }

    return AddressKind::kPublic;
}

bool IsLoopbackHost(const std::string& host) {
    std::string lower;
    lower.reserve(host.size());
    for (char c : host)
        lower += (char)((c >= 'A' && c <= 'Z') ? c - 'A' + 'a' : c);

    if (lower == "localhost" || lower == "::1" || lower == "[::1]")
        return true;
    if (lower.size() > 10 && lower.compare(lower.size() - 10, 10, ".localhost") == 0)
        return true;
    return ClassifyIPv4(lower) == AddressKind::kLoopback;
}

bool ShouldMapPort(bool enabled, const std::string& bind_address) {
    return Compiled() && enabled && !IsLoopbackHost(bind_address);
}

#if !defined(VBAM_ENABLE_UPNP)

// The build has no UPnP: nothing is mapped and no address is looked up.

namespace {
bool g_enabled = true;
}  // namespace

bool Compiled() {
    return false;
}

void SetEnabled(bool enabled) {
    g_enabled = enabled;
}

bool Enabled() {
    return g_enabled;
}

bool OnServerListening(uint16_t, const std::string&) {
    return false;
}

void OnServerClosed() {}

void DeliverMessages() {}

int ActiveSessions() {
    return 0;
}

void Shutdown(int) {}

void QueryExternalAddressAsync(std::function<void(const std::string&)> done) {
    if (done)
        done(std::string());
}

#else  // VBAM_ENABLE_UPNP

namespace {

// How long SSDP discovery waits for the router's answer.
constexpr int kDiscoveryMs = 2000;
// The lease asked for: a day. A crash leaves the mapping behind for at most
// that long.
constexpr const char* kLeaseSeconds = "86400";
// While the server runs the lease is renewed every half of it, so a renewal
// the router refuses leaves half a day to retry in; a failed one is retried
// every kRenewCheck. The renewal timer goes by the wall clock, checked every
// kRenewCheck: a steady clock may stand still while the computer sleeps,
// and one that wakes after the lease ran out renews (re-adds) at once.
constexpr auto kRenewInterval = std::chrono::hours(12);
constexpr auto kRenewCheck = std::chrono::minutes(5);
constexpr const char* kDescription = "VisualBoyAdvance-M link";
// UPnP error 725: the router only takes permanent (0) leases.
constexpr int kOnlyPermanentLeasesSupported = 725;

struct Session {
    uint16_t port = 0;
    std::string bind_address;
    bool stop = false;      // guarded by State::mutex
    bool finished = false;  // guarded by State::mutex
    std::string external;   // guarded by State::mutex
};

struct State {
    std::mutex mutex;
    std::condition_variable changed;  // a session stopped or finished
    bool enabled = true;
    bool shut_down = false;
    std::shared_ptr<Session> current;
    std::vector<std::pair<std::shared_ptr<Session>, std::thread> > sessions;
    std::vector<std::string> messages;
    std::atomic<bool> has_messages{false};
};

// Never destroyed: detached workers may still be finishing at exit.
State& GetState() {
    static State* state = new State;
    return *state;
}

std::string Format(const char* format, ...)
#if defined(__GNUC__)
    __attribute__((format(printf, 1, 2)))
#endif
    ;

std::string Format(const char* format, ...) {
    char buf[512];
    va_list args;
    va_start(args, format);
    vsnprintf(buf, sizeof(buf), format, args);
    va_end(args);
    return buf;
}

// Queues a session's message, unless its server has closed since: the result
// of a server that is gone would only confuse the next one.
void Post(const Session& session, std::string message) {
    State& st = GetState();
    std::lock_guard<std::mutex> lock(st.mutex);
    if (session.stop)
        return;
    st.messages.push_back(std::move(message));
    st.has_messages.store(true, std::memory_order_release);
}

// Joins the workers that are done; call with the mutex held.
void ReapLocked(State& st) {
    for (auto it = st.sessions.begin(); it != st.sessions.end();) {
        if (it->first->finished) {
            if (it->second.joinable())
                it->second.join();
            it = st.sessions.erase(it);
        } else {
            ++it;
        }
    }
}

// Winsock for the lifetime of one lookup: the link's SFML sockets start it
// too, but nothing says they have by the time a dialog asks for the address.
// WSAStartup() is reference-counted.
struct WinsockScope {
#if defined(_WIN32)
    bool started = false;
    WinsockScope() {
        WSADATA data;
        started = WSAStartup(0x0202, &data) == 0;
    }
    ~WinsockScope() {
        if (started)
            WSACleanup();
    }
#endif
};

// The router, found over SSDP. `ok` is false when there is none.
struct Igd {
    WinsockScope winsock;  // first: outlives the URLs freed below
    bool ok = false;
    int status = UPNP_NO_IGD;
    UPNPUrls urls{};
    IGDdatas data{};
    std::string lan_address;
    std::string wan_address;

    Igd() {
        int error = 0;
        UPNPDev* devices = upnpDiscover(kDiscoveryMs, nullptr, nullptr, UPNP_LOCAL_PORT_ANY,
                                        0 /* IPv4 */, 2 /* TTL */, &error);
        if (!devices)
            return;

        char lan[64] = {0};
        char wan[64] = {0};
        status = UPNP_GetValidIGD(devices, &urls, &data, lan, sizeof(lan), wan, sizeof(wan));
        freeUPNPDevlist(devices);

        if (status == UPNP_NO_IGD)
            return;

        lan_address = lan;
        wan_address = wan;
        ok = status == UPNP_CONNECTED_IGD || status == UPNP_PRIVATEIP_IGD;
    }

    ~Igd() {
        if (status != UPNP_NO_IGD)
            FreeUPNPUrls(&urls);
    }

    Igd(const Igd&) = delete;
    Igd& operator=(const Igd&) = delete;

    std::string ExternalAddress() {
        char ext[64] = {0};
        if (UPNP_GetExternalIPAddress(urls.controlURL, data.first.servicetype, ext) ==
                UPNPCOMMAND_SUCCESS &&
            ext[0])
            return ext;
        return wan_address;
    }
};

std::string NotReachableNote(const std::string& external) {
    const AddressKind kind = ClassifyIPv4(external);
    if (kind == AddressKind::kSharedCgn)
        return Format(_("The router's internet address %s is carrier-grade NAT, so players "
                        "on the internet still cannot connect."),
                      external.c_str());
    return Format(_("The router's internet address %s is private (another router is in "
                    "front of it), so players on the internet still cannot connect."),
                  external.c_str());
}

// Adds the mapping, holds (and renews) it until the session is stopped, then
// removes it.
void MapPort(Igd& igd, const std::shared_ptr<Session>& session) {
    State& st = GetState();
    const int port = session->port;

    // The address the router forwards to: the bind address when the server
    // listens on one interface, else the one that reaches the router.
    std::string client = igd.lan_address;
    if (ClassifyIPv4(session->bind_address) != AddressKind::kInvalid &&
        session->bind_address != "0.0.0.0")
        client = session->bind_address;

    const std::string external = igd.ExternalAddress();
    const std::string port_str = std::to_string(port);
    const char* lease = kLeaseSeconds;

    // Whether the router forwards the UDP port as well, and why not.
    int udp_rc = UPNPCOMMAND_SUCCESS;
    auto add_mapping = [&] {
        const int rc = UPNP_AddPortMapping(igd.urls.controlURL, igd.data.first.servicetype,
                                           port_str.c_str(), port_str.c_str(), client.c_str(), kDescription,
                                           "TCP", nullptr, lease);
        // The link's datagrams, on the same port. The link runs without
        // them, so a router that refuses this one is not an error.
        if (rc == UPNPCOMMAND_SUCCESS)
            udp_rc = UPNP_AddPortMapping(igd.urls.controlURL, igd.data.first.servicetype, port_str.c_str(),
                                         port_str.c_str(), client.c_str(), kDescription, "UDP", nullptr, lease);
        return rc;
    };

    std::unique_lock<std::mutex> lock(st.mutex);

    // A server on the same port that just closed may still be removing its
    // mapping: let it finish first, or it would remove this one.
    st.changed.wait(lock, [&] {
        if (session->stop)
            return true;
        for (const auto& s : st.sessions) {
            if (s.first != session && s.first->port == session->port && !s.first->finished)
                return false;
        }
        return true;
    });
    if (session->stop)
        return;
    lock.unlock();

    int rc = add_mapping();
    if (rc == kOnlyPermanentLeasesSupported) {
        lease = "0";
        rc = add_mapping();
    }

    if (rc != UPNPCOMMAND_SUCCESS) {
        Post(*session,
             Format(_("UPnP: the router did not forward port %d (%s). Forward it to this "
                      "computer by hand, for TCP and UDP, to host over the internet."),
                    port, strupnperror(rc)));
        return;
    }

    // What is forwarded: both, or the connection's port alone, on which the
    // link runs without its datagrams.
    const std::string forwards = udp_rc == UPNPCOMMAND_SUCCESS
        ? Format(_("UPnP: the router forwards TCP and UDP port %d to this computer."), port)
        : Format(_("UPnP: the router forwards TCP port %d to this computer, but not UDP port %d (%s): "
                   "the link works, less smoothly over long distances."),
              port, port, strupnperror(udp_rc));
    if (external.empty()) {
        Post(*session, forwards);
    } else if (IsPublic(ClassifyIPv4(external))) {
        Post(*session, forwards + " " + Format(_("Players on the internet connect to %s."), external.c_str()));
    } else {
        Post(*session, forwards + " " + NotReachableNote(external));
    }

    // Renew a timed lease until the server closes.
    bool renew_reported = false;
    bool renew_failed = false;
    auto renewed = std::chrono::system_clock::now();
    lock.lock();
    session->external = external;
    while (!st.changed.wait_for(lock, kRenewCheck, [&] { return session->stop; })) {
        if (strcmp(lease, "0") == 0)
            continue;
        const auto now = std::chrono::system_clock::now();
        // A clock set back counts as due: better a renewal early than late.
        if (!renew_failed && now >= renewed && now - renewed < kRenewInterval)
            continue;

        lock.unlock();
        rc = add_mapping();
        renew_failed = rc != UPNPCOMMAND_SUCCESS;
        if (!renew_failed) {
            renewed = now;
            renew_reported = false;
        } else if (!renew_reported) {
            renew_reported = true;
            Post(*session,
                 Format(_("UPnP: the router did not renew the forwarding of port %d (%s)."),
                        port, strupnperror(rc)));
        }
        lock.lock();
    }
    lock.unlock();

    UPNP_DeletePortMapping(igd.urls.controlURL, igd.data.first.servicetype, port_str.c_str(), "TCP",
                           nullptr);
    UPNP_DeletePortMapping(igd.urls.controlURL, igd.data.first.servicetype, port_str.c_str(), "UDP",
                           nullptr);
}

void RunSession(std::shared_ptr<Session> session) {
    State& st = GetState();

    auto stopped = [&] {
        std::lock_guard<std::mutex> lock(st.mutex);
        return session->stop;
    };

    {
        Igd igd;

        if (!igd.ok) {
            Post(*session, Format(_("UPnP: no router answered. To host over the internet, forward "
                                    "TCP and UDP port %d to this computer on your router."),
                                  (int)session->port));
        } else if (!stopped()) {
            MapPort(igd, session);
        }
    }

    std::lock_guard<std::mutex> lock(st.mutex);
    session->finished = true;
    st.changed.notify_all();
}

}  // namespace

bool Compiled() {
    return true;
}

void SetEnabled(bool enabled) {
    State& st = GetState();
    std::lock_guard<std::mutex> lock(st.mutex);
    st.enabled = enabled;
}

bool Enabled() {
    State& st = GetState();
    std::lock_guard<std::mutex> lock(st.mutex);
    return st.enabled;
}

bool OnServerListening(uint16_t port, const std::string& bind_address) {
    State& st = GetState();
    std::lock_guard<std::mutex> lock(st.mutex);

    ReapLocked(st);

    if (st.shut_down || !ShouldMapPort(st.enabled, bind_address))
        return false;

    // A server that was never closed (should not happen): let its worker go.
    if (st.current) {
        st.current->stop = true;
        st.changed.notify_all();
    }

    // Whatever an earlier server had to say is stale now.
    st.messages.clear();
    st.has_messages.store(false, std::memory_order_release);

    auto session = std::make_shared<Session>();
    session->port = port;
    session->bind_address = bind_address;
    st.current = session;
    st.sessions.emplace_back(session, std::thread(RunSession, session));
    return true;
}

void OnServerClosed() {
    State& st = GetState();
    std::lock_guard<std::mutex> lock(st.mutex);

    if (st.current) {
        st.current->stop = true;
        st.current.reset();
        st.changed.notify_all();
    }

    ReapLocked(st);
}

void DeliverMessages() {
    State& st = GetState();
    if (!st.has_messages.load(std::memory_order_acquire))
        return;

    std::vector<std::string> messages;
    {
        std::lock_guard<std::mutex> lock(st.mutex);
        messages.swap(st.messages);
        st.has_messages.store(false, std::memory_order_release);
    }

    for (const std::string& message : messages)
        systemScreenMessage(message.c_str());
}

int ActiveSessions() {
    State& st = GetState();
    std::lock_guard<std::mutex> lock(st.mutex);
    ReapLocked(st);
    return (int)st.sessions.size();
}

void Shutdown(int timeout_ms) {
    State& st = GetState();
    std::unique_lock<std::mutex> lock(st.mutex);

    st.shut_down = true;
    st.current.reset();
    for (auto& s : st.sessions)
        s.first->stop = true;
    st.changed.notify_all();

    st.changed.wait_for(lock, std::chrono::milliseconds(timeout_ms), [&] {
        for (auto& s : st.sessions) {
            if (!s.first->finished)
                return false;
        }
        return true;
    });

    ReapLocked(st);

    // A router that has not answered yet: leave its worker to finish (or to
    // be ended with the process); State is never destroyed.
    for (auto& s : st.sessions)
        s.second.detach();
    st.sessions.clear();
}

void QueryExternalAddressAsync(std::function<void(const std::string&)> done) {
    if (!done)
        return;

    State& st = GetState();
    {
        std::lock_guard<std::mutex> lock(st.mutex);
        if (st.shut_down)
            return;

        if (!st.enabled) {
            done(std::string());
            return;
        }

        if (st.current && !st.current->external.empty()) {
            done(st.current->external);
            return;
        }
    }

    // Detached: it only touches State, under the mutex, and calls `done`
    // only while Shutdown() has not run.
    std::thread([done = std::move(done)] {
        std::string external;
        {
            Igd igd;
            if (igd.ok)
                external = igd.ExternalAddress();
        }

        State& st = GetState();
        std::lock_guard<std::mutex> lock(st.mutex);
        if (!st.shut_down)
            done(external);
    }).detach();
}

#endif  // VBAM_ENABLE_UPNP

}  // namespace link_upnp
