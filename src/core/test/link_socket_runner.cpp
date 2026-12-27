// Two-process harness for the LAN / TCP socket link.
//
// Usage: link_socket_runner --test <name> [--latency-ms <ms>]
//                           [--net <profile>]
//   handshake            Server then client on 127.0.0.1; both must reach
//                        LINK_OK and the client must be player 2.
//   handshake_retry      Client starts ~400 ms BEFORE the server listens;
//                        the connect-retry path must still converge.
//   cable                One 16-bit multiplayer exchange: master data
//                        0xCAFE and slave data 0xBEEF must cross.
//   pause                A master that stops emulating must hold a slave
//                        ahead of it frozen; one running without
//                        transfers must let it run on (keepalive).
//   gb                   8 GB serial byte swaps through gbStartLink (server
//                        master) and gbLinkUpdate (client slave); each
//                        answered byte gets its own reply.
//   gb_late              The same, with the slave answering byte 3 after
//                        the master has timed out on it: the late reply
//                        must not be taken for byte 4's.
//   gb_collide           Both sides clock a byte at once: the server's
//                        wins (the client gets 0xff at once and answers
//                        it), then a byte crosses.
//   disconnect           Client dies with no goodbye mid-session; the
//                        server must notice and wait for it to reconnect.
//   disconnect_goodbye   Client closes cleanly (goodbye frame); same
//                        expectation via the framed-goodbye path.
//   reconnect            The server's link closes and starts again: the
//                        client must reconnect by itself; then the client's
//                        closes and starts again: the server must take it
//                        back. A cable exchange must cross each time.
//   bind_conflict        Server bind failures: a busy port must report
//                        "already in use", and a non-local bind address
//                        must warn and fall back to all interfaces.
//   banner               Against a fake server: a client must refuse one
//                        with no banner (older), another protocol version,
//                        another link type or an unknown mode, and say so.
//   seats                Visitors to a server that are no players (one that
//                        leaves, one that says something else, one that says
//                        nothing) must not keep a player's place; and a Game
//                        Boy server for more than two is refused.
//   gp                   General-Purpose (RCNT GPIO) mode over the socket:
//                        driven pin levels cross in both directions,
//                        undriven lines read pull-up 1s, and an SI falling
//                        edge raises the slave's serial IRQ.
//   multiboot            A client without a cartridge gets a program from the
//                        server and runs it, on the built-in BIOS
//                        (link_multiboot.h).
//   resume_cable         With --net cut: hundreds of cable exchanges (or GB
//   resume_gb            bytes) over a path reset again and again: every
//                        one crosses once and in order, the session resumed
//                        each time, never dropped.
//   path_break_cable     With --net cut, blackhole or idle: a cable session
//   path_break_gb        (or a GB one) whose path breaks mid-session must
//                        end on both sides without the link holding the
//                        emulation, and close promptly.
//
// The port is derived from the parent pid so parallel runs don't collide.
// The second process must use the same port: on Windows it is this
// executable run again (a new pid), so the port travels through
// VBAM_LINK_TEST_PORT, which the parent sets before StartChild() and the
// child reads back in main(); on POSIX the fork inherits it in memory
// either way.
//
// Each test's other instance is a child function started with StartChild()
// (link_test_support.h): forked on POSIX, this executable run again on
// Windows.
//
// --latency-ms puts an Internet link's latency between the two: the server
// runs a LatencyProxy (link_latency_proxy.h) that holds every byte for that
// many milliseconds each way, and the client connects to the proxy instead
// of the server. The delay is fixed, so the runs are as repeatable as on a
// bare loopback link. --net gives the proxy a whole profile instead
// (link_latency_proxy.h: jitter, stalls, a rate limit, split and merged
// reads, a path slower one way, or one that breaks). It travels to the
// Windows child like the port does, in VBAM_LINK_TEST_NET.
//
// --remote-listen / --remote-connect run the two sides on two hosts, the
// same test on each (link_remote.h); the host that listens runs the parent
// and the server.

#if defined(_WIN32)
// Before link_test_support.h, whose windows.h would otherwise pull in the
// conflicting winsock 1.x headers.
#include <winsock2.h>
#endif

#include "link_multiboot.h"
#include "link_test_support.h"
#include "link_latency_proxy.h"

#include <string>

#include "core/gba/linkUpnp.h"

#if !defined(_WIN32)
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#endif

// ---- Raw-listener helpers (bind_conflict) -----------------------------------
//
// The core's own sockets go through SFML; the busy-port test opens a plain
// listener of its own, which needs the platform's socket API directly.

#if defined(_WIN32)
typedef SOCKET sock_t;
#else
typedef int sock_t;
#endif

static int sock_last_error()
{
#if defined(_WIN32)
    return WSAGetLastError();
#else
    return errno;
#endif
}

// err must be the value sock_last_error() captured right after the failed
// call: by the time a CHECK prints, its own first fprintf may have clobbered
// errno (Windows' last-error is likewise per-thread state, captured the same
// way).
static const char* sock_error_text(int err)
{
#if defined(_WIN32)
    static char buf[24];
    snprintf(buf, sizeof(buf), "winsock error %d", err);
    return buf;
#else
    return strerror(err);
#endif
}

static bool sock_ok(sock_t s)
{
#if defined(_WIN32)
    return s != INVALID_SOCKET;
#else
    return s >= 0;
#endif
}

static void sock_close(sock_t s)
{
#if defined(_WIN32)
    closesocket(s);
#else
    close(s);
#endif
}

static void pump_connect(const char* what, double deadline_s) {
    char msg[256] = { 0 };
    for (;;) {
        ConnectionState st = ConnectLinkUpdate(msg, sizeof(msg));
        if (st == LINK_OK)
            return;
        CHECK(st == LINK_NEEDS_UPDATE, "%s: connect failed: %d (%s)", what,
            (int)st, msg);
        CHECK(now_seconds() < deadline_s, "%s: connect timed out (%s)", what,
            msg);
        // The wx dialog polls every 50 ms; the client's pre-established
        // path returns immediately, so pace it the same way here.
        sleep_us(20 * 1000);
    }
}

// The path between the two (--latency-ms, --net); inactive for a direct
// loopback link.
static NetProfile g_net;
static LatencyProxy g_latency_proxy;

// Where the client connects with --latency-ms: below the test port range
// (20000-29999), so still clear of every ephemeral range.
static uint16_t latency_proxy_port() {
    return RemoteProxyPort((uint16_t)(IP_LINK_PORT - 10000));
}

// Bring up a 2-player session. Parent = server/master, child = client/slave.
// server_delay_ms delays the server's listen to exercise the client's
// connect-retry path.
static void establish(Barrier& b, bool child, LinkMode mode,
    int server_delay_ms) {
    SetLinkTimeout(500);
    if (!child) {
        if (server_delay_ms > 0)
            sleep_us((unsigned)server_delay_ms * 1000);
        EnableLinkServer(true, 1);
        ConnectionState st = InitLink(mode);
        CHECK(st == LINK_NEEDS_UPDATE, "server InitLink returned %d", (int)st);
        if (g_net.active()) {
            CHECK(RemoteStartProxy(g_latency_proxy, latency_proxy_port(),
                      IP_LINK_PORT, g_net),
                "cannot start the latency proxy on port %u",
                (unsigned)latency_proxy_port());
            fprintf(stderr, "net: %s\n", g_net.Describe().c_str());
        }
        pump_connect("server", now_seconds() + 20.0);
    } else {
        EnableLinkServer(false, 0);
        CHECK(SetLinkServerHost(RemoteServerHost()), "SetLinkServerHost failed");
        if (g_net.active())
            IP_LINK_PORT = latency_proxy_port();
        ConnectionState st = InitLink(mode);
        CHECK(st == LINK_NEEDS_UPDATE, "client InitLink returned %d", (int)st);
        // The client-first case (server_delay_ms > 0 on the server side):
        // the connect fails or stays in flight and retries on the core's
        // own clock until the server comes up; the pump just has to survive
        // that without a LINK_ERROR the core never reports.
        pump_connect("client", now_seconds() + 20.0);
        CHECK(GetLinkPlayerId() == 1, "client is player %d, want 1",
            GetLinkPlayerId());
    }
    CHECK(GetLinkMode() == mode, "mode dropped after connect");
    // Nagle's algorithm would hold each of the link's tiny frames until the
    // one before is acknowledged: tens of milliseconds an exchange.
    int sockets = 0, nodelay = 0;
    GetLinkSocketNoDelay(&sockets, &nodelay);
    CHECK(sockets > 0 && nodelay == sockets,
        "%d of %d link sockets send with Nagle's delay", sockets - nodelay,
        sockets);
    b.sync(); // both sides connected
}

// ---- handshake --------------------------------------------------------------

static void handshake_client(Barrier& b) {
    establish(b, true, LINK_CABLE_SOCKET, 0);
    b.sync();
    CloseLink();
}

static int run_handshake(int server_delay_ms) {
    Barrier b;
    Child child = StartChild(b, "handshake_client", handshake_client);
    establish(b, false, LINK_CABLE_SOCKET, server_delay_ms);
    b.sync();
    CloseLink();
    expect_child_success(child);
    return 0;
}

// ---- cable ------------------------------------------------------------------

static void cable_slave(Barrier& b) {
    establish(b, true, LINK_CABLE_SOCKET, 0);

    io_write16(COMM_SIODATA8, 0xBEEF);
    StartLink(TestGBA(), 0x2000); // MULTIPLAYER mode, slave
    // The master's word lands in SIOMULTI0 when the slave answers the
    // incoming frame (CheckConn -> Send).
    double deadline = now_seconds() + 15.0;
    while (io_read16(COMM_SIOMULTI0) != 0xCAFE) {
        CHECK(GetLinkMode() == LINK_CABLE_SOCKET,
            "slave: link dropped during exchange");
        CHECK(now_seconds() < deadline,
            "slave timed out: SIOMULTI0=0x%04x",
            io_read16(COMM_SIOMULTI0));
        CheckLinkConnection();
        LinkUpdate(TestGBA(), 80000);
    }

    b.sync(); // both sides verified before teardown
    CloseLink();
}

static int run_cable() {
    Barrier b;
    Child child = StartChild(b, "cable_slave", cable_slave);
    establish(b, false, LINK_CABLE_SOCKET, 0);

    io_write16(COMM_SIODATA8, 0xCAFE);
    // Keep starting transfers until the slave's word lands in
    // SIOMULTI1; each missed frame costs one bounded 50 ms retry.
    double deadline = now_seconds() + 15.0;
    while (io_read16(COMM_SIOMULTI1) != 0xBEEF) {
        CHECK(GetLinkMode() == LINK_CABLE_SOCKET,
            "master: link dropped during exchange");
        CHECK(now_seconds() < deadline,
            "master timed out: SIOMULTI1=0x%04x",
            io_read16(COMM_SIOMULTI1));
        StartLink(TestGBA(), 0x2080); // MULTIPLAYER, start bit (no-op mid-transfer)
        LinkUpdate(TestGBA(), 80000); // crosses the trtimeend pacing threshold
    }

    b.sync(); // both sides verified before teardown
    CloseLink();
    expect_child_success(child);
    return 0;
}

// ---- multiboot --------------------------------------------------------------

static void multiboot_receiver(Barrier& b) {
    establish(b, true, LINK_CABLE_SOCKET, 0);
    multiboot::Start(false);
    b.sync();
    multiboot::Receive();
    multiboot::ReceiveNormal();
    b.sync(); // both sides verified before teardown
    CloseLink();
}

static int run_multiboot() {
    Barrier b;
    Child child = StartChild(b, "multiboot_receiver", multiboot_receiver);
    establish(b, false, LINK_CABLE_SOCKET, 0);
    multiboot::Start(true);
    b.sync();
    multiboot::Send();
    multiboot::SendNormal();
    b.sync(); // both sides verified before teardown
    CloseLink();
    expect_child_success(child);
    return 0;
}

// ---- slave_commit -----------------------------------------------------------

// The slave must complete a transfer (busy bit cleared, SIOMULTI written,
// serial IRQ flagged) at the hardware transfer time, WITHOUT the master
// starting another transfer. The old code parked the slave's commit inside
// Recv() until the master's NEXT start frame arrived, so the last transfer
// before any pause in the master's stream hung uncommitted and every
// master-side lull became 50 ms emulation stalls accumulating toward a
// bogus "Link timeout." (Pokémon's burst-per-frame protocol trips both.)
static void slave_commit_slave(Barrier& b) {
    establish(b, true, LINK_CABLE_SOCKET, 0);

    io_write16(COMM_SIODATA8, 0xBEEF);
    StartLink(TestGBA(), 0x6000); // MULTIPLAYER mode + IRQ enable, slave
    b.sync();
    // The commit writes SIOMULTI1 and clears the busy bit; both must land
    // without a second master frame.
    double deadline = now_seconds() + 15.0;
    while (io_read16(COMM_SIOMULTI1) != 0xBEEF
        || (io_read16(COMM_SIOCNT) & 0x80) != 0) {
        CHECK(GetLinkMode() == LINK_CABLE_SOCKET,
            "slave: link dropped during exchange");
        CHECK(now_seconds() < deadline,
            "slave commit still pending: SIOCNT=0x%04x SIOMULTI1=0x%04x",
            io_read16(COMM_SIOCNT), io_read16(COMM_SIOMULTI1));
        CheckLinkConnection();
        LinkUpdate(TestGBA(), 80000);
    }
    CHECK(io_read16(COMM_SIOMULTI0) == 0xCAFE,
        "slave: SIOMULTI0=0x%04x, want 0xCAFE", io_read16(COMM_SIOMULTI0));
    // With SIOCNT bit 14 set the completion must flag the serial IRQ (IE is
    // zero in this harness, so the flag just sticks in IF).
    CHECK((io_read16(0x202) & 0x80) != 0,
        "slave: serial IRQ not flagged (IF=0x%04x)", io_read16(0x202));
    // Absent slots read back 0xffff, never stale zeros: gen-3 games scan
    // all four slots and treat anything else as "no partner".
    CHECK(io_read16(COMM_SIOMULTI2) == 0xffff
            && io_read16(COMM_SIOMULTI3) == 0xffff,
        "slave: absent slots read 0x%04x/0x%04x, want 0xffff",
        io_read16(COMM_SIOMULTI2), io_read16(COMM_SIOMULTI3));
    b.sync();
    CloseLink();
}

static int run_slave_commit() {
    Barrier b;
    Child child = StartChild(b, "slave_commit_slave", slave_commit_slave);
    establish(b, false, LINK_CABLE_SOCKET, 0);

    io_write16(COMM_SIODATA8, 0xCAFE);
    b.sync(); // slave is in multi mode and pumping
    StartLink(TestGBA(), 0x2080); // exactly ONE transfer
    double deadline = now_seconds() + 15.0;
    while (io_read16(COMM_SIOMULTI1) != 0xBEEF) {
        CHECK(GetLinkMode() == LINK_CABLE_SOCKET,
            "master: link dropped during exchange");
        CHECK(now_seconds() < deadline,
            "master timed out: SIOMULTI1=0x%04x",
            io_read16(COMM_SIOMULTI1));
        LinkUpdate(TestGBA(), 80000);
    }
    // No further StartLink: the slave must commit on its own clock.
    b.sync(); // slave verified its commit
    CloseLink();
    expect_child_success(child);
    return 0;
}

// ---- pause ------------------------------------------------------------------

// The synched pause, and its way out. Once a session is live, a slave that
// runs ahead of its master's transfer stream holds -- no emulation -- until
// the master's next transfer. A master that stops emulating (a modal
// dialog, a dragged or minimized window) sends nothing, and the slave must
// stay frozen with it instead of running its game past the partner. A
// master that is running but has nothing to transfer (Pokémon in the Cable
// Club room) sends a keepalive, and the slave must then run on: holding it
// deadlocked both sides.
static const int kPauseFrameTicks = 280896;
static const double kPauseStallSeconds = 2.5;

static void pause_slave(Barrier& b) {
    establish(b, true, LINK_CABLE_SOCKET, 0);

    io_write16(COMM_SIODATA8, 0xBEEF);
    StartLink(TestGBA(), 0x6000); // MULTIPLAYER mode + IRQ enable, slave
    double deadline = now_seconds() + 15.0;
    while (io_read16(COMM_SIOMULTI0) != 0xCAFE
        || (io_read16(COMM_SIOCNT) & 0x80) != 0) {
        CHECK(GetLinkMode() == LINK_CABLE_SOCKET,
            "slave: link dropped during exchange");
        CHECK(now_seconds() < deadline, "slave: first exchange timed out");
        CheckLinkConnection();
        LinkUpdate(TestGBA(), 80000);
    }
    b.sync(); // the session is live; the master stalls now

    // Emulate in small steps. While the master is stalled the steps must
    // stop at the clock-ahead cap (3 frames past the last transfer); past
    // the stall the keepalive must let them run on.
    // Across hosts, what the master sent before it stalled (its clock ran
    // on while its first transfer crossed the path) can still be arriving
    // after the barrier, and rightly lets the slave run up to that clock:
    // there the slave must stand still once it has all arrived.
    const bool remote = RemotePeer::Get().active();
    const double t0 = now_seconds();
    long long total = 0, during_stall = 0, settled = -1;
    while (total < 40LL * kPauseFrameTicks) {
        CHECK(GetLinkMode() == LINK_CABLE_SOCKET, "slave: link dropped");
        CHECK(now_seconds() < t0 + 20.0,
            "slave still held %.1f s after the master resumed (%lld ticks)",
            now_seconds() - t0 - kPauseStallSeconds, total);
        if (now_seconds() < t0 + kPauseStallSeconds - 0.5)
            during_stall = total;
        if (settled < 0 && now_seconds() >= t0 + 1.0)
            settled = total;
        LinkUpdate(TestGBA(), 4096);
        total += 4096;
    }
    if (remote)
        CHECK(during_stall - settled < kPauseFrameTicks,
            "slave ran %lld ticks (%.1f frames) in the second second of the master's stall",
            during_stall - settled, (double)(during_stall - settled) / kPauseFrameTicks);
    else
        CHECK(during_stall < 5LL * kPauseFrameTicks,
            "slave ran %lld ticks (%.1f frames) while the master was stalled",
            during_stall, (double)during_stall / kPauseFrameTicks);
    b.sync();
    CloseLink();
}

static int run_pause() {
    Barrier b;
    Child child = StartChild(b, "pause_slave", pause_slave);
    establish(b, false, LINK_CABLE_SOCKET, 0);

    io_write16(COMM_SIODATA8, 0xCAFE);
    double deadline = now_seconds() + 15.0;
    while (io_read16(COMM_SIOMULTI1) != 0xBEEF) {
        CHECK(GetLinkMode() == LINK_CABLE_SOCKET,
            "master: link dropped during exchange");
        CHECK(now_seconds() < deadline,
            "master timed out: SIOMULTI1=0x%04x", io_read16(COMM_SIOMULTI1));
        StartLink(TestGBA(), 0x2080);
        LinkUpdate(TestGBA(), 80000);
    }
    b.sync();

    // Stalled: no emulation, so nothing goes out.
    sleep_us((unsigned)(kPauseStallSeconds * 1e6));
    // Running without transfers: ~57 frames, far past the keepalive's 4.
    for (int i = 0; i < 200; i++) {
        CHECK(GetLinkMode() == LINK_CABLE_SOCKET, "master: link dropped");
        LinkUpdate(TestGBA(), 80000);
        sleep_us(1000);
    }
    b.sync(); // the slave ran on
    CloseLink();
    expect_child_success(child);
    return 0;
}

// ---- idle_overflow ----------------------------------------------------------

// linktime wraps negative after ~128 s of emulated idle; the slave's send
// gate (linktime >= transfer_start_time_from_master) was then unsatisfiable
// and the master starved into "Link timeout." Regression: idle both sides
// past the wrap, then assert an exchange still completes.
static void idle_overflow_slave(Barrier& b) {
    establish(b, true, LINK_CABLE_SOCKET, 0);

    StartLink(TestGBA(), 0x2000); // multi mode before idling
    // 3 * 2^30 ticks of idle: linktime wraps negative after the second.
    for (int i = 0; i < 3; i++)
        LinkUpdate(TestGBA(), 0x40000000);
    b.sync(); // both sides idled past the overflow

    io_write16(COMM_SIODATA8, 0xBEEF);
    double deadline = now_seconds() + 15.0;
    while (io_read16(COMM_SIOMULTI0) != 0xCAFE) {
        CHECK(GetLinkMode() == LINK_CABLE_SOCKET,
            "slave: link dropped after idle overflow");
        CHECK(now_seconds() < deadline,
            "slave timed out after idle overflow: SIOMULTI0=0x%04x",
            io_read16(COMM_SIOMULTI0));
        CheckLinkConnection();
        LinkUpdate(TestGBA(), 80000);
        // Pace to roughly real time: an unpaced loop advances emulated
        // ticks ~100x faster than a real emulator and would climb out
        // of the negative-linktime window before the master's
        // wall-clock timeout, hiding the very bug this test guards
        // against.
        sleep_us(4000);
    }

    b.sync();
    CloseLink();
}

static int run_idle_overflow() {
    Barrier b;
    Child child = StartChild(b, "idle_overflow_slave", idle_overflow_slave);
    establish(b, false, LINK_CABLE_SOCKET, 0);

    // 3 * 2^30 ticks of idle: linktime wraps negative after the second.
    for (int i = 0; i < 3; i++)
        LinkUpdate(TestGBA(), 0x40000000);
    b.sync(); // both sides idled past the overflow

    io_write16(COMM_SIODATA8, 0xCAFE);
    double deadline = now_seconds() + 15.0;
    while (io_read16(COMM_SIOMULTI1) != 0xBEEF) {
        CHECK(GetLinkMode() == LINK_CABLE_SOCKET,
            "master: link dropped after idle overflow");
        CHECK(now_seconds() < deadline,
            "master timed out after idle overflow: SIOMULTI1=0x%04x",
            io_read16(COMM_SIOMULTI1));
        StartLink(TestGBA(), 0x2080);
        LinkUpdate(TestGBA(), 80000);
    }

    b.sync();
    CloseLink();
    expect_child_success(child);
    return 0;
}

// ---- gb ---------------------------------------------------------------------

// Whether the last gbStartLink() was answered, from the link observer.
static bool g_gb_answered = false;
static void observe_gb(const LinkObservation& e) {
    if (e.kind == LINK_OBSERVED_GB_EXCHANGE)
        g_gb_answered = e.addr != 0;
}

// The slave answers each of the master's 8 bytes with one of its own. With
// late_byte, it gets to that byte only late_ms after it has come -- after
// the master has given up on it (a stall, a path slower than the timeout).
static void gb_slave_run(Barrier& b, int late_byte, int timeout_ms,
    unsigned late_ms) {
    establish(b, true, LINK_GAMEBOY_SOCKET, 0);
    SetLinkTimeout(timeout_ms);

    int received = 0;
    bool was_late = false;
    double deadline = now_seconds() + 20.0;
    while (received < 8) {
        CHECK(now_seconds() < deadline, "slave stuck after %d/8 bytes",
            received);
        if (received == late_byte && !was_late) {
            was_late = true;
            sleep_us(late_ms * 1000);
        }
        uint16_t r = gbLinkUpdate((uint8_t)(0x90 + received), 1);
        if (r & 1) {
            uint8_t dat = (uint8_t)(r >> 8);
            CHECK(dat == (uint8_t)(0x40 + received),
                "slave: byte %d is 0x%02x, want 0x%02x", received, dat,
                0x40 + received);
            received++;
        }
        sleep_us(1000);
    }
    b.sync();
    CloseLink();
}

static const int kGbLateByte = 3;
static const int kGbLateTimeoutMs = 500;
static void gb_slave(Barrier& b) { gb_slave_run(b, -1, 2000, 0); }
static void gb_late_slave(Barrier& b) {
    gb_slave_run(b, kGbLateByte, kGbLateTimeoutMs, 750);
}

static int run_gb(const char* slave_name, void (*slave)(Barrier&),
    int late_byte, int timeout_ms) {
    Barrier b;
    Child child = StartChild(b, slave_name, slave);
    establish(b, false, LINK_GAMEBOY_SOCKET, 0);
    SetLinkTimeout(timeout_ms);
    SetLinkObserver(observe_gb);

    int timed_out = 0;
    for (int i = 0; i < 8; i++) {
        // No retry: a re-send would be a byte the slave was never meant to
        // get.
        uint8_t dat = gbStartLink((uint8_t)(0x40 + i));
        if (!g_gb_answered) {
            // Timed out: the game gets 0xff. The slave still gets the byte
            // and answers it, late, and that reply must not be taken for a
            // later byte's: the GB protocol has no sequence numbers, and the
            // two games would stay a byte apart from then on.
            CHECK(i == late_byte || g_net.active(),
                "byte %d: no answer within %d ms", i, timeout_ms);
            CHECK(dat == 0xff, "byte %d: timed out with 0x%02x", i, dat);
            timed_out++;
            continue;
        }
        CHECK(i != late_byte,
            "byte %d: answered, though the slave held it past the timeout", i);
        CHECK(dat == (uint8_t)(0x90 + i),
            "byte %d: master got 0x%02x, want 0x%02x", i, dat, 0x90 + i);
    }
    SetLinkObserver(nullptr);
    if (timed_out)
        fprintf(stderr, "master: %d of 8 exchanges timed out\n", timed_out);
    b.sync();
    CloseLink();
    expect_child_success(child);
    return 0;
}

// Both games clock a transfer at the same moment. On a cable neither shifts
// in the other's byte; over the network two emulators can stay in phase and
// collide forever (see GBLinkExchange), so the server's transfer wins: the
// client gets 0xff at once, and its game answers the server's transfer when
// it next listens. Then one byte the usual way, to show the link carries on
// in step.
static const int kGbCollideTimeoutMs = 3000;

static void gb_collide_slave(Barrier& b) {
    establish(b, true, LINK_GAMEBOY_SOCKET, 0);
    SetLinkTimeout(kGbCollideTimeoutMs);
    SetLinkObserver(observe_gb);
    b.sync(); // together
    const double t0 = now_seconds();
    const uint8_t dat = gbStartLink(0x5a);
    const double took = now_seconds() - t0;
    CHECK(!g_gb_answered && dat == 0xff,
        "slave: both clocking, got 0x%02x (answered %d)", dat,
        (int)g_gb_answered);
    CHECK(took < kGbCollideTimeoutMs / 2000.0,
        "slave: the collision took %.2f s, as long as the timeout", took);
    // Then listen: the master's colliding byte, then the next one.
    const uint8_t want[2] = { 0xa5, 0x33 };
    for (int i = 0; i < 2; i++) {
        const double deadline = now_seconds() + 10.0;
        for (;;) {
            CHECK(now_seconds() < deadline, "slave: no byte %d after the collision", i);
            const uint16_t r = gbLinkUpdate((uint8_t)(0x77 + i), 1);
            if (r & 1) {
                CHECK((r >> 8) == want[i], "slave: byte %d is 0x%02x, want 0x%02x", i,
                    r >> 8, want[i]);
                break;
            }
            sleep_us(1000);
        }
    }
    SetLinkObserver(nullptr);
    b.sync();
    CloseLink();
}

static int run_gb_collide() {
    Barrier b;
    Child child = StartChild(b, "gb_collide_slave", gb_collide_slave);
    establish(b, false, LINK_GAMEBOY_SOCKET, 0);
    SetLinkTimeout(kGbCollideTimeoutMs);
    SetLinkObserver(observe_gb);
    b.sync(); // together
    uint8_t dat = gbStartLink(0xa5);
    CHECK(g_gb_answered && dat == 0x77,
        "master: the collision got 0x%02x (answered %d), want 0x77", dat,
        (int)g_gb_answered);
    dat = gbStartLink(0x33);
    CHECK(g_gb_answered && dat == 0x78,
        "master: after the collision got 0x%02x (answered %d), want 0x78", dat,
        (int)g_gb_answered);
    SetLinkObserver(nullptr);
    b.sync();
    CloseLink();
    expect_child_success(child);
    return 0;
}

// ---- disconnect -------------------------------------------------------------

// The child's two exits: the clean variant sends the framed goodbye before
// returning; the hard variant just returns, and the process dying with the
// session open is the drop under test (no goodbye, no FIN handshake help).
static void disconnect_child(Barrier& b) {
    establish(b, true, LINK_CABLE_SOCKET, 0);
    ChildProcessEndsHere();
}

static void disconnect_goodbye_child(Barrier& b) {
    establish(b, true, LINK_CABLE_SOCKET, 0);
    CloseLink(); // sends the framed goodbye
}

static int run_disconnect(bool clean_goodbye) {
    Barrier b;
    Child child = StartChild(b,
        clean_goodbye ? "disconnect_goodbye_child" : "disconnect_child",
        clean_goodbye ? disconnect_goodbye_child : disconnect_child);

    // The server side of the session the child drops: establish() here so
    // the child's connect has something to reach, then wait for the drop.
    establish(b, false, LINK_CABLE_SOCKET, 0);

    expect_child_success(child);

    // Drive the master's transfer loop. A player that said goodbye ended
    // the session: it waits for the player to come back, the games
    // unlinked (IsLinkReconnecting). One that just vanished may be back on
    // a new connection with the session where it was: the session is held
    // for that (IsLinkResuming).
    io_write16(COMM_SIODATA8, 0x1111);
    double deadline = now_seconds() + 10.0;
    while (clean_goodbye ? !IsLinkReconnecting() : !IsLinkResuming()) {
        CHECK(now_seconds() < deadline,
            "server never noticed the %s disconnect",
            clean_goodbye ? "clean" : "hard");
        CHECK(clean_goodbye || !IsLinkReconnecting(),
            "the hard disconnect ended the session instead of holding it");
        CHECK(!clean_goodbye || !IsLinkResuming(),
            "the clean disconnect is held for a resume");
        if (!IsLinkResuming()) {
            StartLink(TestGBA(), 0x2080);
            LinkUpdate(TestGBA(), 80000);
        }
        CheckLinkConnection();
    }
    if (clean_goodbye) {
        CHECK(GetLinkMode() == LINK_DISCONNECTED,
            "the link still reports a session while it reconnects");
    } else {
        CHECK(GetLinkMode() == LINK_CABLE_SOCKET,
            "the held session reports mode %d", (int)GetLinkMode());
    }
    CHECK(GetOpenLinkMode() == LINK_CABLE_SOCKET,
        "the session reports mode %d", (int)GetOpenLinkMode());
    CloseLink();
    CHECK(!IsLinkReconnecting() && !IsLinkResuming()
            && GetOpenLinkMode() == LINK_DISCONNECTED,
        "CloseLink() left the session open");
    return 0;
}

// ---- reconnect --------------------------------------------------------------

// One cable exchange, on each side: the master sends `mine` until the
// slave's `theirs` comes back, the slave answers with `mine` until the
// master's `theirs` has come.
static void exchange_master(uint16_t mine, uint16_t theirs) {
    io_write16(COMM_SIODATA8, mine);
    double deadline = now_seconds() + 15.0;
    while (io_read16(COMM_SIOMULTI1) != theirs) {
        CHECK(GetLinkMode() == LINK_CABLE_SOCKET,
            "master: link dropped during exchange");
        CHECK(now_seconds() < deadline, "master timed out: SIOMULTI1=0x%04x",
            io_read16(COMM_SIOMULTI1));
        StartLink(TestGBA(), 0x2080);
        LinkUpdate(TestGBA(), 80000);
    }
}

static void exchange_slave(uint16_t mine, uint16_t theirs) {
    io_write16(COMM_SIODATA8, mine);
    StartLink(TestGBA(), 0x2000);
    double deadline = now_seconds() + 15.0;
    while (io_read16(COMM_SIOMULTI0) != theirs) {
        CHECK(GetLinkMode() == LINK_CABLE_SOCKET,
            "slave: link dropped during exchange");
        CHECK(now_seconds() < deadline, "slave timed out: SIOMULTI0=0x%04x",
            io_read16(COMM_SIOMULTI0));
        CheckLinkConnection();
        LinkUpdate(TestGBA(), 80000);
    }
}

// Runs the link the way a frontend does (a frame at a time, the per-frame
// check included) until `message` is on screen and the session is up.
static void run_until_relinked(const char* who, bool master,
    const char* message) {
    double deadline = now_seconds() + 30.0;
    while (strcmp(g_last_screen_message, message) != 0
        || GetLinkMode() != LINK_CABLE_SOCKET) {
        CHECK(GetOpenLinkMode() == LINK_CABLE_SOCKET,
            "%s: the session closed instead of reconnecting", who);
        CHECK(now_seconds() < deadline,
            "%s: never reconnected (last message \"%s\")", who,
            g_last_screen_message);
        if (master)
            StartLink(TestGBA(), 0x2080);
        LinkUpdate(TestGBA(), 80000);
        CheckLinkConnection();
        sleep_us(16 * 1000);
    }
}

static void reconnect_client(Barrier& b) {
    establish(b, true, LINK_CABLE_SOCKET, 0);
    exchange_slave(0xB001, 0xA001);
    b.sync(); // first exchange done

    // The server's link closes and starts again: this side reconnects.
    g_last_screen_message[0] = 0;
    b.sync(); // the server has closed its link
    run_until_relinked("client", false, "Reconnected to the server.");
    exchange_slave(0xB002, 0xA002);
    b.sync(); // second exchange done

    // Now this side's link closes and starts again, as a restarted
    // client's would: the server takes it back.
    CloseLink();
    b.sync(); // the client has closed its link
    b.sync(); // the server is waiting for it
    // IP_LINK_PORT still names the proxy's port with --latency-ms / --net.
    ConnectionState st = InitLink(LINK_CABLE_SOCKET);
    CHECK(st == LINK_NEEDS_UPDATE, "client InitLink returned %d", (int)st);
    pump_connect("client again", now_seconds() + 30.0);
    exchange_slave(0xB003, 0xA003);
    b.sync(); // third exchange done
    CloseLink();
}

static int run_reconnect() {
    Barrier b;
    Child child = StartChild(b, "reconnect_client", reconnect_client);
    establish(b, false, LINK_CABLE_SOCKET, 0);
    exchange_master(0xA001, 0xB001);
    b.sync(); // first exchange done

    CloseLink();
    b.sync(); // the server has closed its link
    EnableLinkServer(true, 1);
    ConnectionState st = InitLink(LINK_CABLE_SOCKET);
    CHECK(st == LINK_NEEDS_UPDATE, "server InitLink returned %d", (int)st);
    pump_connect("server again", now_seconds() + 30.0);
    exchange_master(0xA002, 0xB002);
    b.sync(); // second exchange done

    b.sync(); // the client has closed its link
    double deadline = now_seconds() + 15.0;
    while (!IsLinkReconnecting()) {
        CHECK(now_seconds() < deadline,
            "server never noticed the client leave");
        StartLink(TestGBA(), 0x2080);
        LinkUpdate(TestGBA(), 80000);
        CheckLinkConnection();
    }
    g_last_screen_message[0] = 0;
    b.sync(); // the server is waiting for it
    run_until_relinked("server", true, "All players reconnected.");
    exchange_master(0xA003, 0xB003);
    b.sync(); // third exchange done
    CloseLink();
    expect_child_success(child);
    return 0;
}

// ---- path_break -------------------------------------------------------------

// A path that breaks mid-session (--net with cut, blackhole or idle): both
// sides keep the link busy until it breaks, and must come through it. No
// call into the link may hold the emulation for long (a frozen window),
// and CloseLink() must return promptly. A path that went silent for good
// (blackhole) must end the session on each side -- the link reports the
// drop, or nothing has come through for a while (a vanished peer that
// nothing tells of). One that was reset, or forgotten by a router (cut,
// idle), is resumed: the session must never drop, be resumed at least
// once, and carry traffic again afterwards.
static const double kMaxHoldSeconds = 3.0;
static const double kQuietSeconds = 8.0;

// Times one call into the link.
struct HoldTimer {
    double t0 = now_seconds();
    const char* who;
    const char* what;
    HoldTimer(const char* w, const char* c) : who(w), what(c) {}
    ~HoldTimer() {
        const double took = now_seconds() - t0;
        CHECK(took < kMaxHoldSeconds, "%s: %s held the emulation %.1f s", who,
            what, took);
    }
};

// Runs `step` (one round of the link's traffic; true when something came
// through) until the session ends. True when the link reported the drop.
template <typename Step>
static bool run_until_break(Barrier& b, const char* who, LinkMode mode,
    Step step) {
    CHECK(g_net.breaks(), "path_break needs --net with cut, blackhole or idle");
    const bool resumes = !g_net.blackhole_ms;
    const double start = now_seconds();
    double give_up = start + (resumes ? 10.0 : 40.0);
    double last_progress = start;
    bool went_quiet = false;
    bool resuming = false;
    int resumed = 0;
    const int resumes_before = g_resumes_seen;
    int rounds = 0;
    for (;;) {
        if (resumes) {
            CHECK(GetLinkMode() == mode,
                "%s: the session dropped after %d rounds (the link said \"%s\" / \"%s\")", who, rounds,
                g_last_screen_message, g_last_system_message);
            CHECK(!IsLinkReconnecting(), "%s: the session ended instead of resuming",
                who);
            if (IsLinkResuming()) {
                if (!resuming)
                    resumed++;
                resuming = true;
                CheckLinkConnection();
                sleep_us(2000);
                last_progress = now_seconds();
                CHECK(now_seconds() < give_up + 30.0, "%s: never resumed", who);
                continue;
            }
            resuming = false;
            if (now_seconds() >= give_up) {
                // A transfer that met the break resumes it inside the call
                // (the Game Boy link's exchange, the cable's waiting
                // transfer), so a side may never see it resuming between
                // two: the link's message counts too, and the proxy (on
                // this side, if any) counts the breaks.
                CHECK(resumed > 0 || g_resumes_seen > resumes_before
                        || g_latency_proxy.Broken() > 0,
                    "%s: the path never broke", who);
                CHECK(now_seconds() - last_progress < kQuietSeconds,
                    "%s: nothing came through after the resume", who);
                fprintf(stderr, "%s: %d rounds, resumed %d times\n", who, rounds,
                    resumed);
                // The other side may still be in a transfer a break cut
                // off, which needs this side to resume: keep the link
                // serviced a while.
                const double done = now_seconds();
                while (now_seconds() - done < 3.0 || IsLinkResuming()) {
                    CHECK(now_seconds() - done < 30.0, "%s: never resumed", who);
                    CheckLinkConnection();
                    sleep_us(1000);
                }
                return false;
            }
        }
        // A router forgets only a path that carries nothing, and a session
        // keeps its path busy: both sides go quiet a while (paused, a
        // menu with no link traffic), as long as three of its timeouts.
        // They meet at the barrier first, so the quiet spells line up.
        if (g_net.idle_ms && !went_quiet && now_seconds() - start > 1.0) {
            went_quiet = true;
            b.sync();
            const unsigned ms = 3 * g_net.idle_ms;
            fprintf(stderr, "%s: quiet for %u ms\n", who, ms);
            sleep_us(ms * 1000);
            last_progress = now_seconds();
            give_up += ms / 1000.0;
        }
        if (GetLinkMode() != mode) {
            fprintf(stderr, "%s: the link reported the drop after %d rounds\n",
                who, rounds);
            return true;
        }
        if (now_seconds() - last_progress > kQuietSeconds) {
            CHECK(!resumes, "%s: nothing came for %.0f s after %d rounds", who,
                kQuietSeconds, rounds);
            fprintf(stderr, "%s: nothing came for %.0f s after %d rounds\n", who,
                kQuietSeconds, rounds);
            return false;
        }
        if (now_seconds() >= give_up) {
            // The time ran out since the check at the top (a coarse clock
            // can tick between the two): a resuming path is checked there.
            CHECK(resumes, "%s: the path never broke", who);
            continue;
        }
        if (step(rounds))
            last_progress = now_seconds();
        rounds++;
    }
}

static void close_promptly(const char* who) {
    HoldTimer t(who, "CloseLink");
    CloseLink();
}

static void path_break_cable_slave(Barrier& b) {
    establish(b, true, LINK_CABLE_SOCKET, 0);
    uint16_t last = 0;
    run_until_break(b, "slave", LINK_CABLE_SOCKET, [&](int n) {
        io_write16(COMM_SIODATA8, (uint16_t)(0x5000 + (n & 0xfff)));
        {
            HoldTimer t("slave", "StartLink");
            StartLink(TestGBA(), 0x2000);
        }
        {
            HoldTimer t("slave", "CheckLinkConnection/LinkUpdate");
            CheckLinkConnection();
            LinkUpdate(TestGBA(), 80000);
        }
        const uint16_t got = io_read16(COMM_SIOMULTI0);
        const bool moved = got != last;
        last = got;
        return moved;
    });
    b.sync();
    close_promptly("slave");
}

static int run_path_break_cable() {
    Barrier b;
    Child child = StartChild(b, "path_break_cable_slave", path_break_cable_slave);
    establish(b, false, LINK_CABLE_SOCKET, 0);
    uint16_t last = 0;
    run_until_break(b, "master", LINK_CABLE_SOCKET, [&](int n) {
        io_write16(COMM_SIODATA8, (uint16_t)(0xA000 + (n & 0xfff)));
        HoldTimer t("master", "StartLink/LinkUpdate");
        StartLink(TestGBA(), 0x2080);
        LinkUpdate(TestGBA(), 80000);
        CheckLinkConnection();
        const uint16_t got = io_read16(COMM_SIOMULTI1);
        const bool moved = got != last;
        last = got;
        return moved;
    });
    b.sync();
    close_promptly("master");
    expect_child_success(child);
    return 0;
}

static void path_break_gb_slave(Barrier& b) {
    establish(b, true, LINK_GAMEBOY_SOCKET, 0);
    run_until_break(b, "slave", LINK_GAMEBOY_SOCKET, [&](int n) {
        HoldTimer t("slave", "gbLinkUpdate");
        const uint16_t r = gbLinkUpdate((uint8_t)n, 1);
        CheckLinkConnection();
        sleep_us(500);
        return (r & 1) != 0;
    });
    b.sync();
    close_promptly("slave");
}

static int run_path_break_gb() {
    Barrier b;
    Child child = StartChild(b, "path_break_gb_slave", path_break_gb_slave);
    establish(b, false, LINK_GAMEBOY_SOCKET, 0);
    run_until_break(b, "master", LINK_GAMEBOY_SOCKET, [&](int n) {
        bool answered;
        {
            HoldTimer t("master", "gbStartLink");
            // A slave that is gone leaves the link's 0xff.
            answered = gbStartLink((uint8_t)(0x40 + (n & 0x3f))) != 0xff;
        }
        CheckLinkConnection();
        return answered;
    });
    b.sync();
    close_promptly("master");
    expect_child_success(child);
    return 0;
}

// ---- resume -----------------------------------------------------------------

// With --net cut=MS: every connection is reset MS after it opens, again and
// again. The session must survive each: the connection is resumed, nothing
// sent is lost or repeated, and the link never reports a drop. Both sides
// hold while it resumes, as the frontends do (IsLinkResuming).
// Values and bytes that cross; --rounds N for both (a slow path).
static int g_resume_cable_rounds = 400;
// The time the resume tests may take on top of the others': over a typical
// Internet path each of the values is two round trips (the master's and the
// one that brings the slave's answer back), and the path is reset every few
// seconds.
static const int kResumeSeconds = 210;
// A slave fails when this long passes without the master's next value: a
// path slower than the typical (a continent away, with loss) takes longer
// in all, and the watchdog covers a hang.
static const double kResumeStallSeconds = 60.0;
// How long a transfer waits for its answer: across hosts, longer, for the
// retransmissions a lossy path adds on top of the test's own stalls.
static int ResumeLinkTimeout() {
    return RemotePeer::Get().active() ? 5000 : 2000;
}
static int g_resume_gb_bytes = 300;

// Counts the resumes one side has been through.
struct ResumeCounter {
    bool resuming = false;
    int count = 0;
    // True while the link is being resumed (the caller holds).
    bool Hold(const char* who) {
        CHECK(!IsLinkReconnecting(), "%s: the session ended instead of resuming", who);
        const bool now = IsLinkResuming();
        if (now && !resuming)
            count++;
        resuming = now;
        if (now) {
            CheckLinkConnection();
            sleep_us(2000);
        }
        return now;
    }
};

// The slave answers each of the master's values with its own, numbered the
// same: the master sends A000+k until B000+k comes back.
static void resume_cable_slave(Barrier& b) {
    establish(b, true, LINK_CABLE_SOCKET, 0);
    SetLinkTimeout(ResumeLinkTimeout());
    ResumeCounter rc;
    int last = -1;
    io_write16(COMM_SIODATA8, 0xBFFF);
    StartLink(TestGBA(), 0x2000);
    double deadline = now_seconds() + 90.0;
    while (last < g_resume_cable_rounds) {
        CHECK(now_seconds() < deadline, "slave stuck after value %d", last);
        CHECK(GetLinkMode() == LINK_CABLE_SOCKET, "slave: link dropped after value %d",
            last);
        if (rc.Hold("slave"))
            continue;
        CheckLinkConnection();
        LinkUpdate(TestGBA(), 80000);
        const uint16_t v = io_read16(COMM_SIOMULTI0);
        if ((v & 0xf000) != 0xA000)
            continue;
        const int k = v & 0xfff;
        if (k == last)
            continue;
        CHECK(k == last + 1, "slave: value %d after %d (lost or repeated)", k, last);
        last = k;
        deadline = now_seconds() + kResumeStallSeconds;
        io_write16(COMM_SIODATA8, (uint16_t)(0xB000 + k));
        StartLink(TestGBA(), 0x2000);
    }
    fprintf(stderr, "slave: %d values, %d resumes\n", last, rc.count);
    CHECK(rc.count >= 2, "slave: resumed %d times, want 2 or more", rc.count);
    b.sync();
    CloseLink();
}

static int run_resume_cable() {
    CHECK(g_net.cut_ms, "resume_cable needs --net with cut");
    Barrier b;
    Child child = StartChild(b, "resume_cable_slave", resume_cable_slave);
    establish(b, false, LINK_CABLE_SOCKET, 0);
    SetLinkTimeout(ResumeLinkTimeout());
    ResumeCounter rc;
    for (int k = 0; k <= g_resume_cable_rounds; k++) {
        io_write16(COMM_SIODATA8, (uint16_t)(0xA000 + k));
        const double deadline = now_seconds() + 30.0;
        // The last value only tells the slave to stop: it never answers.
        const double stop_at = now_seconds() + 0.5;
        while (k == g_resume_cable_rounds ? now_seconds() < stop_at
                                       : io_read16(COMM_SIOMULTI1) != 0xB000 + k) {
            CHECK(now_seconds() < deadline, "master: value %d not answered: 0x%04x", k,
                io_read16(COMM_SIOMULTI1));
            CHECK(GetLinkMode() == LINK_CABLE_SOCKET,
                "master: link dropped at value %d", k);
            if (rc.Hold("master"))
                continue;
            StartLink(TestGBA(), 0x2080);
            LinkUpdate(TestGBA(), 80000);
            CheckLinkConnection();
        }
    }
    fprintf(stderr, "master: %d values, %d resumes\n", g_resume_cable_rounds, rc.count);
    // The master resumes inside the transfer the break cut off, so it may
    // never be seen resuming between two; the proxy counts the breaks.
    CHECK(rc.count + g_latency_proxy.Broken() >= 2,
        "master: resumed %d times (%d breaks), want 2 or more", rc.count,
        g_latency_proxy.Broken());
    b.sync();
    CloseLink();
    expect_child_success(child);
    return 0;
}

static void resume_gb_slave(Barrier& b) {
    establish(b, true, LINK_GAMEBOY_SOCKET, 0);
    SetLinkTimeout(ResumeLinkTimeout());
    ResumeCounter rc;
    int received = 0;
    const double start = now_seconds();
    double deadline = start + 90.0;
    while (received < g_resume_gb_bytes) {
        CHECK(now_seconds() < deadline, "slave stuck after %d bytes", received);
        CHECK(GetLinkMode() == LINK_GAMEBOY_SOCKET, "slave: link dropped after %d bytes",
            received);
        if (rc.Hold("slave"))
            continue;
        const uint16_t r = gbLinkUpdate((uint8_t)(0x90 + received), 1);
        CheckLinkConnection();
        if (r & 1) {
            const uint8_t dat = (uint8_t)(r >> 8);
            CHECK(dat == (uint8_t)(0x40 + received),
                "slave: byte %d is 0x%02x, want 0x%02x", received, dat,
                (uint8_t)(0x40 + received));
            received++;
            deadline = now_seconds() + kResumeStallSeconds;
        }
        sleep_us(1000);
    }
    fprintf(stderr, "slave: %d bytes, %d resumes\n", received, rc.count);
    // The master may still be waiting for the last answer: a break that
    // takes it needs this side to resume, so keep the link serviced a while.
    const double done = now_seconds();
    while (now_seconds() - done < 3.0 || IsLinkResuming()) {
        CHECK(now_seconds() < std::max(deadline, start + 90.0 + kResumeSeconds),
            "slave stuck after the last byte");
        rc.Hold("slave");
        CheckLinkConnection();
        sleep_us(1000);
    }
    b.sync();
    CloseLink();
}

static int run_resume_gb() {
    CHECK(g_net.cut_ms, "resume_gb needs --net with cut");
    Barrier b;
    Child child = StartChild(b, "resume_gb_slave", resume_gb_slave);
    establish(b, false, LINK_GAMEBOY_SOCKET, 0);
    SetLinkTimeout(ResumeLinkTimeout());
    SetLinkObserver(observe_gb);
    ResumeCounter rc;
    for (int i = 0; i < g_resume_gb_bytes; i++) {
        while (rc.Hold("master")) {
        }
        CHECK(GetLinkMode() == LINK_GAMEBOY_SOCKET, "master: link dropped at byte %d",
            i);
        // An exchange that meets a dropped connection waits for the resume
        // (GBLinkExchange), so every byte is answered.
        const uint8_t dat = gbStartLink((uint8_t)(0x40 + i));
        CHECK(g_gb_answered, "byte %d: not answered", i);
        CHECK(dat == (uint8_t)(0x90 + i), "byte %d: master got 0x%02x, want 0x%02x", i,
            dat, (uint8_t)(0x90 + i));
        CheckLinkConnection();
    }
    SetLinkObserver(nullptr);
    fprintf(stderr, "master: %d bytes, %d resumes\n", g_resume_gb_bytes, rc.count);
    b.sync();
    CloseLink();
    expect_child_success(child);
    return 0;
}

// ---- gp ---------------------------------------------------------------------

// RCNT General-Purpose mode, as driven below: 0x8000 selects GP mode; data
// bits SC/SD/SI/SO are 0-3; direction bits (1 = output) are 4-7; bit 8
// enables the serial IRQ on an SI falling edge. The cable crosses SO and
// SI; undriven lines read pull-up 1s. LinkUpdate(80000) crosses the GP
// receive-poll throttle (~TICKS_PER_FRAME / 4) every iteration.

static void gp_wait_nibble(const char* who, uint16_t want) {
    double deadline = now_seconds() + 15.0;
    while ((io_read16(COMM_RCNT) & 0xF) != want) {
        CHECK(GetLinkMode() == LINK_CABLE_SOCKET,
            "%s: link dropped waiting for nibble 0x%x", who, want);
        CHECK(now_seconds() < deadline,
            "%s: RCNT data nibble stuck at 0x%x, want 0x%x", who,
            io_read16(COMM_RCNT) & 0xF, want);
        CheckLinkConnection();
        LinkUpdate(TestGBA(), 80000);
    }
}

static void gp_client(Barrier& b) {
    establish(b, true, LINK_CABLE_SOCKET, 0);

    // (a) All inputs: SI must follow the server's driven SO (low), the
    // other three lines read pull-up 1s.
    StartGPLink(TestGBA(), 0x8000);
    gp_wait_nibble("client", 0xB);
    b.sync();

    // (b) The server raised SO.
    gp_wait_nibble("client", 0xF);
    b.sync();

    // (c) Swap: drive our SO low, the server reads SI = 0.
    StartGPLink(TestGBA(), 0x8080);
    b.sync();
    b.sync(); // server verified nibble 0xB

    // (d) Arm the SI IRQ as all-input (the server is all-input from (c),
    // so SI reads 1), latch the high level, then wait for the falling edge.
    StartGPLink(TestGBA(), 0x8100); // GP, all inputs, SI-IRQ enable
    gp_wait_nibble("client", 0xF);
    CHECK((io_read16(IO_REG_IF) & 0x80) == 0, "IF.7 set before the edge");
    b.sync(); // tell the server to drive SO low
    double deadline = now_seconds() + 15.0;
    while ((io_read16(IO_REG_IF) & 0x80) == 0) {
        CHECK(GetLinkMode() == LINK_CABLE_SOCKET,
            "client: link dropped waiting for the SI IRQ");
        CHECK(now_seconds() < deadline,
            "client: SI falling edge never raised the serial IRQ (RCNT=0x%04x)",
            io_read16(COMM_RCNT));
        CheckLinkConnection();
        LinkUpdate(TestGBA(), 80000);
    }
    CHECK((io_read16(COMM_RCNT) & 4) == 0, "IRQ raised but SI still reads 1");
    b.sync();

    CloseLink();
}

static int run_gp() {
    Barrier b;
    Child child = StartChild(b, "gp_client", gp_client);
    establish(b, false, LINK_CABLE_SOCKET, 0);

    // (a) Drive SO low; our own inputs read pull-up 1s (the all-input
    // client drives nothing) and our SO output reads back its latch.
    StartGPLink(TestGBA(), 0x8080); // GP, SO output, SO = 0
    gp_wait_nibble("server", 0x7);
    b.sync(); // client saw SI = 0 (nibble 0xB)

    // (b) Raise SO; the client's SI must follow.
    StartGPLink(TestGBA(), 0x8088);
    b.sync(); // client saw nibble 0xF

    // (c) Swap directions: the client drives, we read SI = 0.
    StartGPLink(TestGBA(), 0x8000); // all inputs
    b.sync(); // client now drives SO low
    gp_wait_nibble("server", 0xB);
    b.sync(); // direction swap verified

    // (d) SI falling-edge IRQ on the client: it re-armed as all-input
    // with the SI IRQ enabled (SI reads pull-up 1); driving our SO low
    // is the falling edge that must raise its serial IRQ.
    b.sync(); // client latched SI = 1 with the IRQ enabled
    StartGPLink(TestGBA(), 0x8080);
    b.sync(); // client observed IF bit 7

    CloseLink();
    expect_child_success(child);
    return 0;
}

// ---- bind_conflict ----------------------------------------------------------

static int run_bind_conflict() {
    // Occupy the link port with a plain listener.
    sock_t fd = socket(AF_INET, SOCK_STREAM, 0);
    int err = sock_last_error();
    CHECK(sock_ok(fd), "socket failed: %s", sock_error_text(err));
    struct sockaddr_in sa;
    memset(&sa, 0, sizeof(sa));
    sa.sin_family = AF_INET;
    sa.sin_port = htons(IP_LINK_PORT);
    sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    int rc = bind(fd, (struct sockaddr*)&sa, sizeof(sa));
    err = sock_last_error();
    CHECK(rc == 0, "bind failed: %s", sock_error_text(err));
    rc = listen(fd, 1);
    err = sock_last_error();
    CHECK(rc == 0, "listen failed: %s", sock_error_text(err));

    g_last_system_message[0] = 0;
    EnableLinkServer(true, 1);
    ConnectionState st = InitLink(LINK_CABLE_SOCKET);
    CHECK(st == LINK_ERROR, "InitLink on a busy port returned %d", (int)st);
    CHECK(strstr(g_last_system_message, "already in use") != nullptr,
        "unexpected message: \"%s\"", g_last_system_message);
    sock_close(fd);

#if defined(_WIN32)
    // The fallback below really listens on every interface, and on Windows
    // that makes Windows Firewall ask the user to allow the test binary
    // (again after every rebuild). Only the portable part runs here.
    return 0;
#else
    // A non-local bind address must warn and fall back to all interfaces.
    // On a port the system picks: the next one up from this test's is that
    // of whichever test ctest started next, whose client could reach this
    // listener on every interface before its own server listens, and then
    // waits out its connect on a server that is gone.
    {
        sock_t probe = socket(AF_INET, SOCK_STREAM, 0);
        err = sock_last_error();
        CHECK(sock_ok(probe), "socket failed: %s", sock_error_text(err));
        memset(&sa, 0, sizeof(sa));
        sa.sin_family = AF_INET;
        sa.sin_port = 0;
        sa.sin_addr.s_addr = htonl(INADDR_ANY);
        rc = bind(probe, (struct sockaddr*)&sa, sizeof(sa));
        err = sock_last_error();
        CHECK(rc == 0, "bind failed: %s", sock_error_text(err));
        socklen_t len = sizeof(sa);
        rc = getsockname(probe, (struct sockaddr*)&sa, &len);
        err = sock_last_error();
        CHECK(rc == 0, "getsockname failed: %s", sock_error_text(err));
        sock_close(probe);
        IP_LINK_PORT = ntohs(sa.sin_port);
    }
    IP_LINK_BIND_ADDRESS = "203.0.113.1"; // TEST-NET-3, never a local address
    g_last_system_message[0] = 0;
    st = InitLink(LINK_CABLE_SOCKET);
    CHECK(st == LINK_NEEDS_UPDATE,
        "InitLink with a non-local bind address returned %d", (int)st);
    CHECK(strstr(g_last_system_message, "not a local address") != nullptr,
        "unexpected message: \"%s\"", g_last_system_message);
    CloseLink();
    return 0;
#endif
}

// ---- banner -----------------------------------------------------------------

// An SFML packet as it goes on the wire: its length, big-endian, then the
// fields, integers big-endian and strings as a 32-bit length and the bytes.
struct WirePacket {
    std::string data;
    WirePacket& u8(uint8_t v) {
        data.push_back((char)v);
        return *this;
    }
    WirePacket& u16(uint16_t v) { return u8((uint8_t)(v >> 8)).u8((uint8_t)v); }
    WirePacket& u32(uint32_t v) { return u16((uint16_t)(v >> 16)).u16((uint16_t)v); }
    WirePacket& u64(uint64_t v) { return u32((uint32_t)(v >> 32)).u32((uint32_t)v); }
    WirePacket& str(const std::string& v) {
        u32((uint32_t)v.size());
        data += v;
        return *this;
    }
    std::string framed() const {
        WirePacket f;
        f.u32((uint32_t)data.size());
        return f.data + data;
    }
};

// A client of the core against a server that answers with first: it must
// refuse the server, with a message that has want in it.
static void banner_refused(const char* what, LinkMode mode, const WirePacket& first,
    const char* want) {
    sock_t fd = socket(AF_INET, SOCK_STREAM, 0);
    int err = sock_last_error();
    CHECK(sock_ok(fd), "socket failed: %s", sock_error_text(err));
    struct sockaddr_in sa;
    memset(&sa, 0, sizeof(sa));
    sa.sin_family = AF_INET;
    // Any free port: the next one up from this test's belongs to whichever
    // test ctest started next, and its listener may hold it.
    sa.sin_port = 0;
    sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    int rc = bind(fd, (struct sockaddr*)&sa, sizeof(sa));
    err = sock_last_error();
    CHECK(rc == 0, "bind failed: %s", sock_error_text(err));
    rc = listen(fd, 1);
    err = sock_last_error();
    CHECK(rc == 0, "listen failed: %s", sock_error_text(err));
    socklen_t len = sizeof(sa);
    rc = getsockname(fd, (struct sockaddr*)&sa, &len);
    err = sock_last_error();
    CHECK(rc == 0, "getsockname failed: %s", sock_error_text(err));
    IP_LINK_PORT = ntohs(sa.sin_port);

    EnableLinkServer(false, 0);
    CHECK(SetLinkServerHost("127.0.0.1"), "SetLinkServerHost failed");
    ConnectionState st = InitLink(mode);
    CHECK(st == LINK_NEEDS_UPDATE, "%s: client InitLink returned %d", what, (int)st);

    sock_t peer = (sock_t)-1;
    const std::string bytes = first.framed();
    bool sent = false;
    char msg[512] = { 0 };
    const double deadline = now_seconds() + 20.0;
    for (;;) {
        st = ConnectLinkUpdate(msg, sizeof(msg));
        if (st != LINK_NEEDS_UPDATE)
            break;
        if (!sent) {
            // The core's connect is non-blocking: by the time it has been
            // polled once, the connection waits in the listener's queue.
            fd_set rd;
            FD_ZERO(&rd);
            FD_SET(fd, &rd);
            struct timeval tv = { 0, 20000 };
            if (select((int)fd + 1, &rd, nullptr, nullptr, &tv) > 0) {
                peer = accept(fd, nullptr, nullptr);
                CHECK(sock_ok(peer), "%s: accept failed", what);
                CHECK(send(peer, bytes.data(), (int)bytes.size(), 0) == (int)bytes.size(),
                    "%s: send failed", what);
                sent = true;
            }
        } else {
            sleep_us(20 * 1000);
        }
        CHECK(now_seconds() < deadline, "%s: the client never answered", what);
    }
    CHECK(st == LINK_ERROR, "%s: the client took the server (%d: %s)", what, (int)st, msg);
    CHECK(strstr(msg, want) != nullptr, "%s: unexpected message \"%s\"", what, msg);
    fprintf(stderr, "%s: refused: %s\n", what, msg);
    CloseLink();
    if (sock_ok(peer))
        sock_close(peer);
    sock_close(fd);
}

// link_banner::kVersion, whose header needs SFML.
static const uint32_t kProtocolVersion = 5;

// The banner (doc/link-protocol.md): a client refuses a server that speaks
// another version of the protocol, an older one without a banner, or links
// something else. That a client and server of this version link is the
// handshake test.
static int run_banner() {
    WirePacket old;
    old.u16(1).u16(1).u32(0x56424d32).u32(1).u64(12345);
    banner_refused("no banner", LINK_CABLE_SOCKET, old, "older version");

    WirePacket newer;
    newer.str("VBA-M link").u32(99).str("link").u8(0).str("9.9.9").u16(1).u16(1).u64(1);
    banner_refused("version 99", LINK_CABLE_SOCKET, newer, "version 99");

    WirePacket wireless;
    wireless.str("VBA-M link").u32(kProtocolVersion).str("link").u8(1).str("test").u16(1).u16(1).u64(1);
    banner_refused("wireless", LINK_CABLE_SOCKET, wireless, "Wireless Adapter");

    WirePacket cable;
    cable.str("VBA-M link").u32(kProtocolVersion).str("link").u8(0).str("test").u16(1).u16(1).u64(1);
    banner_refused("cable for a Game Boy", LINK_GAMEBOY_SOCKET, cable, "GBA link cable");

    WirePacket unknown;
    unknown.str("VBA-M link").u32(kProtocolVersion).str("teleport").u8(0).str("test").u16(1).u16(1).u64(1);
    banner_refused("unknown mode", LINK_CABLE_SOCKET, unknown, "teleport");
    return 0;
}

// ---- seats ------------------------------------------------------------------

// A plain socket to the server under test, which the server's handshake is
// polled for: it is this process's own.
static sock_t visit() {
    sock_t fd = socket(AF_INET, SOCK_STREAM, 0);
    CHECK(sock_ok(fd), "socket failed: %s", sock_error_text(sock_last_error()));
    struct sockaddr_in sa;
    memset(&sa, 0, sizeof(sa));
    sa.sin_family = AF_INET;
    sa.sin_port = htons((uint16_t)IP_LINK_PORT);
    sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    const int rc = connect(fd, (struct sockaddr*)&sa, sizeof(sa));
    CHECK(rc == 0, "connect failed: %s", sock_error_text(sock_last_error()));
    return fd;
}

// Polls the server until something has come for fd, and returns the packet.
static std::string server_says(sock_t fd, ConnectionState* st) {
    std::string got;
    char msg[256] = { 0 };
    const double deadline = now_seconds() + 20.0;
    for (;;) {
        if (*st == LINK_NEEDS_UPDATE)
            *st = ConnectLinkUpdate(msg, sizeof(msg));
        CHECK(*st == LINK_NEEDS_UPDATE || *st == LINK_OK, "the server failed: %d (%s)", (int)*st, msg);
        fd_set rd;
        FD_ZERO(&rd);
        FD_SET(fd, &rd);
        struct timeval tv = { 0, 10000 };
        if (select((int)fd + 1, &rd, nullptr, nullptr, &tv) > 0) {
            char buf[512];
            const int n = (int)recv(fd, buf, sizeof(buf), 0);
            CHECK(n > 0, "the server closed the connection");
            got.append(buf, (size_t)n);
        }
        if (got.size() >= 4) {
            const uint8_t* d = (const uint8_t*)got.data();
            const size_t size = ((size_t)d[0] << 24) | ((size_t)d[1] << 16) | ((size_t)d[2] << 8) | d[3];
            if (got.size() >= 4 + size)
                return got.substr(4, size);
        }
        CHECK(now_seconds() < deadline, "the server said nothing");
    }
}

// The player number in a banner: 12 bytes from its end (then the number of
// players and the session).
static int banner_player(const std::string& banner) {
    CHECK(banner.size() > 12, "a banner of %u bytes", (unsigned)banner.size());
    const uint8_t* d = (const uint8_t*)banner.data() + banner.size() - 12;
    return (d[0] << 8) | d[1];
}

static void say_hello(sock_t fd) {
    WirePacket hello;
    hello.u32(0x56424d32).u32(kProtocolVersion).u64(0).u16(0).u64(0);
    const std::string bytes = hello.framed();
    CHECK(send(fd, bytes.data(), (int)bytes.size(), 0) == (int)bytes.size(), "send failed");
}

// A server of three players: one is in; then come a visitor that leaves,
// one that says something else, and one that says nothing at all (a port
// scan, a browser). None may keep the place the third player needs.
static int run_seats() {
    EnableLinkServer(true, 2);
    ConnectionState st = InitLink(LINK_CABLE_SOCKET);
    CHECK(st == LINK_NEEDS_UPDATE, "server InitLink returned %d", (int)st);

    sock_t first = visit();
    CHECK(banner_player(server_says(first, &st)) == 1, "the first player is not player 1");
    say_hello(first);

    sock_t leaves = visit();
    CHECK(banner_player(server_says(leaves, &st)) == 2, "the visitor was not given place 2");
    sock_close(leaves);

    sock_t junk = visit();
    CHECK(banner_player(server_says(junk, &st)) == 2, "the place of one that left was not free");
    WirePacket other;
    other.str("GET / HTTP/1.1");
    const std::string bytes = other.framed();
    CHECK(send(junk, bytes.data(), (int)bytes.size(), 0) == (int)bytes.size(), "send failed");

    sock_t silent = visit();
    CHECK(banner_player(server_says(silent, &st)) == 2, "the place of one that is no player was not free");

    sock_t second = visit();
    CHECK(banner_player(server_says(second, &st)) == 2, "the place of a silent one was not free");
    CHECK(st == LINK_NEEDS_UPDATE, "the session started without its players");
    say_hello(second);

    // Ready, for both, and both can resume.
    for (sock_t fd : { first, second }) {
        const std::string ready = server_says(fd, &st);
        CHECK(ready.size() == 2 && ready[0] == 1 && ready[1] == 1, "not a ready packet (%u bytes)",
            (unsigned)ready.size());
    }
    CHECK(st == LINK_OK, "the server did not start: %d", (int)st);
    for (sock_t fd : { first, silent, junk, second })
        sock_close(fd);
    CloseLink();

    // The Game Boy's cable has two ends: a server for more is refused.
    EnableLinkServer(true, 2);
    st = InitLink(LINK_GAMEBOY_SOCKET);
    CHECK(st == LINK_ERROR, "a Game Boy server for three players: InitLink returned %d", (int)st);
    CloseLink();
    return 0;
}

// ---- main -------------------------------------------------------------------

// Every child a test starts, by the name StartChild() gives it.
static const ChildEntry kChildren[] = {
    { "handshake_client", handshake_client },
    { "cable_slave", cable_slave },
    { "slave_commit_slave", slave_commit_slave },
    { "pause_slave", pause_slave },
    { "idle_overflow_slave", idle_overflow_slave },
    { "gb_slave", gb_slave },
    { "gb_late_slave", gb_late_slave },
    { "gb_collide_slave", gb_collide_slave },
    { "disconnect_child", disconnect_child },
    { "disconnect_goodbye_child", disconnect_goodbye_child },
    { "reconnect_client", reconnect_client },
    { "gp_client", gp_client },
    { "multiboot_receiver", multiboot_receiver },
    { "path_break_cable_slave", path_break_cable_slave },
    { "path_break_gb_slave", path_break_gb_slave },
    { "resume_cable_slave", resume_cable_slave },
    { "resume_gb_slave", resume_gb_slave },
};

int main(int argc, char** argv) {
#if defined(_WIN32)
    // bind_conflict opens a plain listener of its own before the core's
    // SFML layer starts winsock; startup is reference-counted, so the
    // core's own WSAStartup is unaffected. 0x0202 is Winsock 2.2 without
    // needing MAKEWORD(), which not every winsock2.h defines.
    WSADATA wsa_data;
    CHECK(WSAStartup(0x0202, &wsa_data) == 0,
        "WSAStartup failed: %d", (int)WSAGetLastError());
#endif

    // The IO register block every test's io_read16/io_write16 needs; the
    // Windows child is a fresh process, so it sets its own up from main()
    // (as link_ipc_test does) rather than inheriting the parent's.
    setup_fake_io();

    const char* test = nullptr;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--test") == 0 && i + 1 < argc)
            test = argv[++i];
        else if (strcmp(argv[i], "--rounds") == 0 && i + 1 < argc)
            set_env("VBAM_LINK_TEST_ROUNDS", argv[++i]);
        else if (strcmp(argv[i], "--latency-ms") == 0 && i + 1 < argc) {
            g_net.SetDelay((unsigned)atoi(argv[++i]));
            set_env("VBAM_LINK_TEST_NET", g_net.Spec().c_str());
        } else if (strcmp(argv[i], "--net") == 0 && i + 1 < argc) {
            std::string bad;
            CHECK(g_net.Parse(argv[++i], &bad), "--net: unknown setting %s",
                bad.c_str());
            set_env("VBAM_LINK_TEST_NET", g_net.Spec().c_str());
        } else
            RemotePeer::Get().ParseArg(argc, argv, &i);
    }
    if (const char* n = getenv("VBAM_LINK_TEST_ROUNDS")) {
        if (atoi(n) > 0)
            g_resume_cable_rounds = g_resume_gb_bytes = atoi(n);
    }
    // The child takes the path from its parent.
    if (const char* n = getenv("VBAM_LINK_TEST_NET")) {
        if (*n) {
            g_net = NetProfile();
            CHECK(g_net.Parse(n), "bad VBAM_LINK_TEST_NET");
        }
    }

    // A pid-derived port keeps parallel ctest jobs and real emulator
    // sessions (default port 5738) out of each other's way. The child
    // reads it back from the environment: CreateProcess and fork both
    // inherit it, and on Windows the child is a fresh process that would
    // otherwise derive a different port from its own pid.
    //
    // The range stays below every platform's ephemeral-port floor
    // (Windows and macOS hand out 49152 and up, Linux 32768 and up):
    // a port in the dynamic range can be taken by any process's
    // outgoing connection at any moment, and a listener bind on top of
    // it fails, which made these tests flaky. 20000-29999 is below all
    // three floors and clear of the well-known services.
    const char* port_env = getenv("VBAM_LINK_TEST_PORT");
    if (port_env && *port_env)
        IP_LINK_PORT = (uint16_t)atoi(port_env);
    else {
        IP_LINK_PORT = FreeLinkTestPort(test_pid());
        char buf[8];
        snprintf(buf, sizeof(buf), "%u", (unsigned)IP_LINK_PORT);
        set_env("VBAM_LINK_TEST_PORT", buf);
    }
    IP_LINK_BIND_ADDRESS = "127.0.0.1";
    // Or the two hosts' (link_remote.h).
    RemoteSetUpLinkAddress();
    // Never ask the router for anything: bind_conflict's fallback below
    // listens on every interface, which UPnP would otherwise forward.
    link_upnp::SetEnabled(false);

#ifndef _WIN32
    // A peer that dies mid-send must surface as a socket error, not kill
    // the process.
    signal(SIGPIPE, SIG_IGN);
#endif

    RemotePeer& remote = RemotePeer::Get();
    // Across hosts, either may wait a while for the other to start.
    // The resume tests make hundreds of round trips through resets.
    // A child re-run on Windows has no --test, so it takes its parent's
    // time from the environment, as it does the port.
    const bool long_test = test && strncmp(test, "resume_", 7) == 0;
    // Across hosts the path may be much slower than typical (see
    // kResumeStallSeconds).
    unsigned watchdog = (remote.active() ? kRemoteWaitSeconds + 120 : 90)
        + (long_test ? kResumeSeconds * (remote.active() ? 3 : 1) : 0);
    const char* watchdog_env = getenv("VBAM_LINK_TEST_WATCHDOG");
    if (watchdog_env && *watchdog_env)
        watchdog = (unsigned)atoi(watchdog_env);
    else {
        char buf[12];
        snprintf(buf, sizeof(buf), "%u", watchdog);
        set_env("VBAM_LINK_TEST_WATCHDOG", buf);
    }
    arm_watchdog(watchdog);
    if (remote.active()) {
        CHECK(test, "--remote-listen and --remote-connect need --test");
        CHECK(strcmp(test, "bind_conflict") != 0,
            "bind_conflict tests this host's own ports: run it on one host");
        CHECK(strcmp(test, "banner") != 0,
            "banner plays the servers itself and has no second player: run it on one host");
        remote.Open(std::string("link_socket_runner ") + test + " net="
            + (g_net.active() ? g_net.Spec() : "none"));
    }

    // A child started by StartChild() on Windows runs here and exits; it
    // takes its parent's port and namespace rather than deriving its own.
    RunChildIfAsked(argc, argv, kChildren,
        sizeof(kChildren) / sizeof(kChildren[0]));

    if (!test) {
        fprintf(stderr,
            "usage: %s --test <handshake|handshake_retry|cable|slave_commit|"
            "pause|idle_overflow|gb|gb_late|gb_collide|disconnect|"
            "disconnect_goodbye|"
            "bind_conflict|gp|multiboot|banner|path_break_cable|path_break_gb|resume_cable|resume_gb> "
            "[--latency-ms <ms>] [--net <profile>] [--rounds <n>] "
            "[--remote-listen ADDR[:PORT] | --remote-connect HOST[:PORT]]\n",
            argv[0]);
        return 2;
    }

    if (strcmp(test, "handshake") == 0)
        return run_handshake(0);
    if (strcmp(test, "seats") == 0)
        return run_seats();
    if (strcmp(test, "handshake_retry") == 0)
        return run_handshake(400);
    if (strcmp(test, "cable") == 0)
        return run_cable();
    if (strcmp(test, "multiboot") == 0)
        return run_multiboot();
    if (strcmp(test, "slave_commit") == 0)
        return run_slave_commit();
    if (strcmp(test, "pause") == 0)
        return run_pause();
    if (strcmp(test, "idle_overflow") == 0)
        return run_idle_overflow();
    if (strcmp(test, "gb") == 0)
        return run_gb("gb_slave", gb_slave, -1, 2000);
    if (strcmp(test, "gb_collide") == 0)
        return run_gb_collide();
    if (strcmp(test, "gb_late") == 0)
        return run_gb("gb_late_slave", gb_late_slave, kGbLateByte,
            kGbLateTimeoutMs);
    if (strcmp(test, "disconnect") == 0)
        return run_disconnect(false);
    if (strcmp(test, "path_break_cable") == 0)
        return run_path_break_cable();
    if (strcmp(test, "path_break_gb") == 0)
        return run_path_break_gb();
    if (strcmp(test, "resume_cable") == 0)
        return run_resume_cable();
    if (strcmp(test, "resume_gb") == 0)
        return run_resume_gb();
    if (strcmp(test, "disconnect_goodbye") == 0)
        return run_disconnect(true);
    if (strcmp(test, "reconnect") == 0)
        return run_reconnect();
    if (strcmp(test, "bind_conflict") == 0)
        return run_bind_conflict();
    if (strcmp(test, "gp") == 0)
        return run_gp();
    if (strcmp(test, "banner") == 0)
        return run_banner();

    fprintf(stderr, "unknown test '%s'\n", test);
    return 2;
}