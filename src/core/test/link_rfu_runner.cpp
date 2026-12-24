// Two-process harness for the Wireless Adapter (RFU) link, without a ROM.
//
// Usage: link_rfu_runner --mode ipc|socket [--latency-ms <ms>]
//                        [--net <profile>] [--pause-ms <ms>] [--rounds <n>]
//                        [--swap]
//
// Each process plays the part of a game's RFU library, word by word over
// SIODATA32/SIOCNT as a game clocks them (the sequences of Pokémon
// Emerald's Direct Corner, from a trace of one): the adapter's login, then
// the parent (this process) opens a room and the child (the second process)
// finds it, joins it and is accepted. Then they play a session of --rounds
// frames: every frame the parent sends a numbered packet (0x24) and takes
// what has come in (0x26); the child waits for the parent's data (0x27,
// then 0x25's wait), takes it (0x26) and answers each packet with one of
// its own (0x25). Every packet has to arrive once, in order, on both sides;
// a packet lost or delivered twice fails the test, as it fails a game's
// session (a block of a trade's party data that never comes). The parent
// may also run no more than a few frames ahead of the child's answers.
//
// --pause-ms stops the child for that long, mid-session, without emulating
// (a window losing focus, a drag): the parent must hold rather than run on
// without it, and the session must carry on afterwards. --latency-ms puts
// an Internet link's delay between the two on sockets, as in
// link_socket_runner, and --net the conditions of a profile
// (link_latency_proxy.h: jitter, stalls, a rate limit, split and merged
// reads, a path slower one way).
//
// --swap plays a session in a room the second process opens, then closes it
// and plays another in one this process opens: a room closed has to be gone
// for the other player, and the next has to be found, whoever opens it.
//
// A --net profile that breaks the path (cut, blackhole, idle) cannot let
// the session finish; then what is checked is that the break is survived:
// no LinkUpdate() holds the emulation for more than kMaxFreezeSeconds, the
// session ends (the link reports the drop, or nothing has come for
// kGiveUpSeconds), and CloseLink() returns promptly.
//
// The adapter's emulation answers by when the partner's data arrived, so
// the words that come back are not the same from run to run; the packets
// that cross are, and that is what is checked.

#if defined(_WIN32)
#include <winsock2.h>
#endif

#include "link_test_support.h"
#include "link_latency_proxy.h"

#include <algorithm>
#include <string>
#include <vector>

static const char* g_mode = "ipc";
static NetProfile g_net;
static unsigned g_pause_ms = 0;
static int g_rounds = 240;
static bool g_swap = false;
static char g_namespace[16];
static LatencyProxy g_latency_proxy;

static const int kFrameTicks = 280896;
// SIOCNT as the game writes it: 32-bit Normal mode, IRQ, start, and its
// own (internal) clock, or the adapter's while it waits for data.
static const uint16_t kCntInternal = 0x5083;
static const uint16_t kCntExternal = 0x5082;
// Words a session's packets carry, so a packet tells its sender and number.
static const uint32_t kParentTag = 0xA5000000;
static const uint32_t kChildTag = 0x5C000000;
// How far the parent may run ahead of the child's answers, in frames: the
// links' pacing holds it within a few, an Internet link's round trip adds
// some.
static const int kMaxLeadFrames = 24;

static uint64_t g_ticks = 0; // this process's emulated clock

static LinkMode rfu_mode() {
    return strcmp(g_mode, "socket") == 0 ? LINK_RFU_SOCKET : LINK_RFU_IPC;
}

static uint32_t io_read32(uint32_t addr) {
    return io_read16(addr) | ((uint32_t)io_read16(addr + 2) << 16);
}

static double g_deadline = 0;

// A broken path (g_net.breaks()) ends the session early.
struct SessionBroken {
    const char* why;
};
static const double kMaxFreezeSeconds = 3.0;
static const double kGiveUpSeconds = 10.0;
static double g_last_progress = 0; // wall time a packet last came in

// For --net idle: one second into the session both sides stop all link
// traffic for three of the router's timeouts (both paused), the only way a
// session's path goes idle. They meet at the barrier first (which keeps the
// link going), so the quiet spells line up: one side still sending while
// the other is quiet keeps the path busy.
static void maybe_go_quiet(Barrier& b, double session_start) {
    static bool went_quiet = false;
    if (!g_net.idle_ms || went_quiet || now_seconds() - session_start < 1.0)
        return;
    went_quiet = true;
    b.sync();
    const unsigned ms = 3 * g_net.idle_ms;
    fprintf(stderr, "quiet for %u ms\n", ms);
    sleep_us(ms * 1000);
    g_deadline += ms / 1000.0;
    g_last_progress = now_seconds();
}
static double g_longest_update = 0;

static void step(int ticks) {
    if (g_net.breaks()) {
        if (GetLinkMode() != rfu_mode())
            throw SessionBroken{ "the link reported the drop" };
        if (now_seconds() - g_last_progress > kGiveUpSeconds)
            throw SessionBroken{ "nothing came for a while" };
    } else
        CHECK(GetLinkMode() == rfu_mode(), "the link dropped (mode %d)",
            (int)GetLinkMode());
    CHECK(now_seconds() < g_deadline, "the session timed out");
    const double t0 = now_seconds();
    LinkUpdate(TestGBA(), ticks);
    const double took = now_seconds() - t0;
    g_longest_update = std::max(g_longest_update, took);
    CHECK(took < kMaxFreezeSeconds, "LinkUpdate held the emulation %.1f s",
        took);
    g_ticks += (uint64_t)ticks;
}

// One 32-bit transfer with the adapter: the word the game clocks out, the
// word that comes back once the adapter completes it.
static uint32_t xfer(uint32_t out, uint16_t cnt) {
    io_write16(COMM_SIODATA32_L, (uint16_t)out);
    io_write16(COMM_SIODATA32_H, (uint16_t)(out >> 16));
    StartLink(TestGBA(), cnt);
    while (io_read16(COMM_SIOCNT) & 0x80)
        step(256);
    return io_read32(COMM_SIODATA32_L);
}

// A command and its data, then its reply's data. For the commands that
// wait for the partner (0x25, 0x27) the reply comes when the partner's data
// is in (0x28), through the transfers the adapter clocks (the game's wait
// with the adapter's clock), and the game acknowledges it (0xA8).
static std::vector<uint32_t> cmd(uint8_t c, const std::vector<uint32_t>& data = {}) {
    uint32_t r = xfer(0x99660000 | ((uint32_t)data.size() << 8) | c, kCntInternal);
    CHECK(r == 0x80000000, "cmd %02X: start answered %08X", c, r);
    for (uint32_t w : data) {
        r = xfer(w, kCntInternal);
        CHECK(r == 0x80000000, "cmd %02X: data answered %08X", c, r);
    }
    r = xfer(0x80000000, kCntInternal);
    const bool waits = c == 0x25 || c == 0x27;
    if (waits) {
        // A5/A7: no data yet; 28: data came. Anything else is the adapter
        // still holding the wait or having given it up (80000000): wait on.
        while (r != 0x99660028) {
            CHECK(r == 0x80000000 || (r >> 16) == 0x9966,
                "cmd %02X: wait answered %08X", c, r);
            r = xfer(0x80000000, kCntExternal);
        }
        r = xfer(0x996600A8, kCntExternal);
        return {};
    }
    CHECK((r >> 16) == 0x9966 && (uint8_t)r == (uint8_t)(c ^ 0x80),
        "cmd %02X: finish answered %08X", c, r);
    std::vector<uint32_t> reply((r >> 8) & 0xff);
    for (uint32_t& w : reply)
        w = xfer(0x80000000, kCntInternal);
    return reply;
}

// The adapter's login (the NINTENDO handshake ends with this word), its
// reset and setup.
static void login() {
    // Once: from then on the adapter takes commands (--swap logs in again
    // for each session).
    static bool logged_in = false;
    if (!logged_in)
        xfer(0xB0BB8001, kCntInternal);
    logged_in = true;
    cmd(0x10);
    cmd(0x17, { 0x00000C3C });
}

// Runs emulated time on to the end of the frame that started at `from`.
static void end_frame(uint64_t from) {
    while (g_ticks - from < (uint64_t)kFrameTicks)
        step(1024);
}

// ---- the session ------------------------------------------------------------

static void bring_up(Barrier& b, bool child) {
    SetLinkTimeout(500);
    if (strcmp(g_mode, "ipc") == 0) {
        // The parent creates the session, so it is the first player; the
        // child joins once it has. (The child is started first: a forked
        // one must not inherit an open link.)
        if (child) {
            b.sync();
            ConnectionState st = InitLink(LINK_RFU_IPC);
            CHECK(st == LINK_OK, "child InitLink returned %d", (int)st);
        } else {
            ConnectionState st = InitLink(LINK_RFU_IPC);
            CHECK(st == LINK_OK, "parent InitLink returned %d", (int)st);
            b.sync();
        }
        b.sync();
        return;
    }
    char msg[256] = { 0 };
    if (!child) {
        EnableLinkServer(true, 1);
        ConnectionState st = InitLink(LINK_RFU_SOCKET);
        CHECK(st == LINK_NEEDS_UPDATE, "server InitLink returned %d", (int)st);
        if (g_net.active()) {
            CHECK(RemoteStartProxy(g_latency_proxy,
                      RemoteProxyPort((uint16_t)(IP_LINK_PORT - 10000)),
                      IP_LINK_PORT, g_net),
                "cannot start the latency proxy");
            fprintf(stderr, "net: %s\n", g_net.Describe().c_str());
        }
        b.sync(); // listening: the client may connect
    } else {
        b.sync(); // a forked child is up before the server listens
        EnableLinkServer(false, 0);
        CHECK(SetLinkServerHost(RemoteServerHost()), "SetLinkServerHost failed");
        if (g_net.active())
            IP_LINK_PORT = RemoteProxyPort((uint16_t)(IP_LINK_PORT - 10000));
        ConnectionState st = InitLink(LINK_RFU_SOCKET);
        CHECK(st == LINK_NEEDS_UPDATE, "client InitLink returned %d", (int)st);
    }
    const double deadline = now_seconds() + 20.0;
    for (;;) {
        ConnectionState st = ConnectLinkUpdate(msg, sizeof(msg));
        if (st == LINK_OK)
            break;
        CHECK(st == LINK_NEEDS_UPDATE, "connect failed: %d (%s)", (int)st, msg);
        CHECK(now_seconds() < deadline, "connect timed out (%s)", msg);
        sleep_us(20 * 1000);
    }
    int sockets = 0, nodelay = 0;
    GetLinkSocketNoDelay(&sockets, &nodelay);
    CHECK(sockets > 0 && nodelay == sockets,
        "%d of %d link sockets send with Nagle's delay", sockets - nodelay,
        sockets);
    b.sync();
}

static void parent_session(Barrier& b) {
    g_deadline = now_seconds() + 100.0;
    g_last_progress = now_seconds();
    login();
    cmd(0x16, { 0x0C020002, 0x0000CEFA, 0, 0x02000184, 0xCECDBFCE, 0xFF });
    cmd(0x19); // open the room
    b.sync(); // the child may look for it now
    // Until a child has joined.
    for (;;) {
        std::vector<uint32_t> r = cmd(0x1a);
        if (!r.empty())
            break;
        end_frame(g_ticks - 1);
    }
    cmd(0x11);

    int next_answer = 0; // the child's answer we expect next
    int round = 0;
    g_last_progress = now_seconds();
    const double session_start = now_seconds();
    while (round < g_rounds || next_answer < g_rounds) {
        maybe_go_quiet(b, session_start);
        const uint64_t frame = g_ticks;
        if (round < g_rounds) {
            CHECK(g_net.breaks() || round - next_answer <= kMaxLeadFrames,
                "the parent ran %d frames ahead of the child's answers",
                round - next_answer);
            cmd(0x24, { kParentTag | (uint32_t)round, (uint32_t)round * 7u,
                          ~(uint32_t)round });
            round++;
        }
        std::vector<uint32_t> r = cmd(0x26);
        if (!r.empty()) {
            CHECK(r.size() == 2 && (r[0] & 0xff000000) == kChildTag,
                "the parent took a packet of %u words, first %08X",
                (unsigned)r.size(), r.empty() ? 0 : r[0]);
            const int n = (int)(r[0] & 0xffffff);
            CHECK(n == next_answer,
                "the parent got answer %d, expected %d (%s)", n, next_answer,
                n < next_answer ? "one came twice" : "one was lost");
            CHECK(r[1] == ~(uint32_t)n * 3u, "answer %d is corrupt", n);
            next_answer++;
            g_last_progress = now_seconds();
        }
        if ((round & 7) == 0)
            cmd(0x11);
        end_frame(frame);
    }
    fprintf(stderr, "parent: %d packets each way crossed\n", g_rounds);
}

static void child_session(Barrier& b) {
    g_deadline = now_seconds() + 100.0;
    g_last_progress = now_seconds();
    login();
    cmd(0x16, { 0x0C020002, 0x0000CEFA, 0, 0x02000104, 0xCECDBFCE, 0xFF });
    cmd(0x1c);
    b.sync(); // the room is open
    uint32_t room = 0;
    for (;;) {
        std::vector<uint32_t> r = cmd(0x1d);
        if (r.size() >= 7) {
            room = r[0] & 0xffff;
            break;
        }
        end_frame(g_ticks - 1);
    }
    cmd(0x1e);
    cmd(0x1f, { room });
    for (;;) {
        std::vector<uint32_t> r = cmd(0x20);
        if (r.size() == 1 && (r[0] & 0xffff) != 0)
            break;
        end_frame(g_ticks - 1);
    }
    cmd(0x21);
    cmd(0x11);

    int next = 0; // the parent's packet we expect next
    bool paused = false;
    g_last_progress = now_seconds();
    cmd(0x27);
    const double session_start = now_seconds();
    while (next < g_rounds) {
        maybe_go_quiet(b, session_start);
        const uint64_t frame = g_ticks;
        if (g_pause_ms && !paused && next == g_rounds / 2) {
            // Mid-session, nothing emulated: the parent must hold.
            paused = true;
            fprintf(stderr, "child: pausing %u ms at packet %d\n", g_pause_ms,
                next);
            sleep_us(g_pause_ms * 1000);
            g_deadline += g_pause_ms / 1000.0;
            g_last_progress = now_seconds();
        }
        std::vector<uint32_t> r = cmd(0x26);
        if (r.empty()) {
            if ((next & 7) == 0)
                cmd(0x11);
            cmd(0x27);
            end_frame(frame);
            continue;
        }
        CHECK(r.size() == 3 && (r[0] & 0xff000000) == kParentTag,
            "the child took a packet of %u words, first %08X",
            (unsigned)r.size(), r[0]);
        const int n = (int)(r[0] & 0xffffff);
        CHECK(n == next, "the child got packet %d, expected %d (%s)", n, next,
            n < next ? "one came twice" : "one was lost");
        CHECK(r[1] == (uint32_t)n * 7u && r[2] == ~(uint32_t)n,
            "packet %d is corrupt", n);
        next++;
        g_last_progress = now_seconds();
        cmd(0x25, { kChildTag | (uint32_t)n, ~(uint32_t)n * 3u });
        end_frame(frame);
    }
    fprintf(stderr, "child: %d packets each way crossed\n", g_rounds);
}

// Plays a side's session; over a path that breaks, until it breaks.
static void run_session(void (*session)(Barrier&), Barrier& b, const char* who) {
    if (!g_net.breaks()) {
        session(b);
        return;
    }
    try {
        session(b);
        // Only a router's idle timeout may never come: the session's
        // traffic can keep the path alive.
        CHECK(g_net.idle_ms && !g_net.cut_ms && !g_net.blackhole_ms,
            "%s: the session finished over a path that breaks", who);
        fprintf(stderr, "%s: the session finished (the path stayed up)\n", who);
    } catch (const SessionBroken& e) {
        fprintf(stderr, "%s: the session ended: %s (longest LinkUpdate %.2f s)\n",
            who, e.why, g_longest_update);
    }
}

// Closes the link, which must not hang on a broken path.
static void close_link() {
    const double t0 = now_seconds();
    CloseLink();
    CHECK(now_seconds() - t0 < kMaxFreezeSeconds, "CloseLink took %.1f s",
        now_seconds() - t0);
}

// --swap: between the two sessions, both adapters are reset, and whoever
// was the guest sees that the room is gone.
static void swap_rooms(Barrier& b, bool was_host) {
    b.sync();
    login();
    b.sync();
    if (!was_host) {
        const double deadline = now_seconds() + 10.0;
        while (!cmd(0x1d).empty()) {
            CHECK(now_seconds() < deadline, "the closed room is still there");
            end_frame(g_ticks - 1);
        }
        fprintf(stderr, "the closed room is gone\n");
    }
    b.sync();
}

// The sessions of one side: the parent's and the child's part, or with
// --swap the other's part first.
static void run_sessions(Barrier& b, bool child) {
    const char* who = child ? "child" : "parent";
    if (g_swap) {
        run_session(child ? parent_session : child_session, b, who);
        swap_rooms(b, child);
    }
    run_session(child ? child_session : parent_session, b, who);
}

static void child_main(Barrier& b) {
    bring_up(b, true);
    run_sessions(b, true);
    b.sync(); // both done; the barrier keeps the link's clock going
    close_link();
}

static const ChildEntry kChildren[] = {
    { "rfu_child", child_main },
};

int main(int argc, char** argv) {
    setup_fake_io();
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--mode") == 0 && i + 1 < argc)
            g_mode = argv[++i];
        else if (strcmp(argv[i], "--latency-ms") == 0 && i + 1 < argc)
            g_net.SetDelay((unsigned)atoi(argv[++i]));
        else if (strcmp(argv[i], "--net") == 0 && i + 1 < argc) {
            std::string bad;
            CHECK(g_net.Parse(argv[++i], &bad), "--net: unknown setting %s",
                bad.c_str());
        }
        else if (strcmp(argv[i], "--pause-ms") == 0 && i + 1 < argc)
            g_pause_ms = (unsigned)atoi(argv[++i]);
        else if (strcmp(argv[i], "--rounds") == 0 && i + 1 < argc)
            g_rounds = atoi(argv[++i]);
        else if (strcmp(argv[i], "--swap") == 0)
            g_swap = true;
        else
            RemotePeer::Get().ParseArg(argc, argv, &i);
    }
    // The child only connects through the proxy; it takes the profile for
    // what to expect of the path.
    const char* net_env = getenv("VBAM_LINK_TEST_NET");
    if (net_env && *net_env) {
        g_net = NetProfile();
        CHECK(g_net.Parse(net_env), "bad VBAM_LINK_TEST_NET");
    }
    const char* port_env = getenv("VBAM_LINK_TEST_PORT");
    if (port_env && *port_env)
        IP_LINK_PORT = (uint16_t)atoi(port_env);
    else {
        IP_LINK_PORT = (uint16_t)(20000 + (test_pid() % 10000));
        char buf[8];
        snprintf(buf, sizeof(buf), "%u", (unsigned)IP_LINK_PORT);
        set_env("VBAM_LINK_TEST_PORT", buf);
    }
    IP_LINK_BIND_ADDRESS = "127.0.0.1";
    // Or the two hosts' (link_remote.h).
    RemoteSetUpLinkAddress();
#ifndef _WIN32
    signal(SIGPIPE, SIG_IGN);
#endif
    RemotePeer& remote = RemotePeer::Get();
    arm_watchdog(remote.active() ? kRemoteWaitSeconds + 300 : 150);
    if (remote.active()) {
        CHECK(strcmp(g_mode, "socket") == 0,
            "only --mode socket crosses hosts");
        char what[256];
        snprintf(what, sizeof(what),
            "link_rfu_runner pause=%u rounds=%d swap=%d net=%s", g_pause_ms, g_rounds, g_swap,
            g_net.active() ? g_net.Spec().c_str() : "none");
        remote.Open(what);
    }

    // The child (re-run on Windows) gets the mode and the rest from the
    // environment.
    const char* mode_env = getenv("VBAM_LINK_TEST_RFU_MODE");
    if (mode_env && *mode_env)
        g_mode = mode_env;
    const char* pause_env = getenv("VBAM_LINK_TEST_PAUSE_MS");
    if (pause_env && *pause_env)
        g_pause_ms = (unsigned)atoi(pause_env);
    const char* rounds_env = getenv("VBAM_LINK_TEST_ROUNDS");
    if (rounds_env && *rounds_env)
        g_rounds = atoi(rounds_env);
    const char* swap_env = getenv("VBAM_LINK_TEST_SWAP");
    if (swap_env && *swap_env)
        g_swap = atoi(swap_env) != 0;
    RunChildIfAsked(argc, argv, kChildren, sizeof(kChildren) / sizeof(kChildren[0]));

    if (strcmp(g_mode, "ipc") != 0 && strcmp(g_mode, "socket") != 0) {
        fprintf(stderr, "usage: %s --mode ipc|socket [--latency-ms <ms>] "
                        "[--net <profile>] [--pause-ms <ms>] [--rounds <n>] "
                        "[--swap] [--remote-listen ADDR[:PORT] | "
                        "--remote-connect HOST[:PORT]]\n",
            argv[0]);
        return 2;
    }
    CHECK(!g_net.active() || strcmp(g_mode, "socket") == 0,
        "--latency-ms and --net need --mode socket");
    set_env("VBAM_LINK_TEST_RFU_MODE", g_mode);
    char buf[16];
    snprintf(buf, sizeof(buf), "%u", g_pause_ms);
    set_env("VBAM_LINK_TEST_PAUSE_MS", buf);
    snprintf(buf, sizeof(buf), "%d", g_rounds);
    set_env("VBAM_LINK_TEST_ROUNDS", buf);
    set_env("VBAM_LINK_TEST_SWAP", g_swap ? "1" : "0");
    set_env("VBAM_LINK_TEST_NET", g_net.active() ? g_net.Spec().c_str() : "");
    snprintf(g_namespace, sizeof(g_namespace), "r%x", (unsigned)test_pid());
    set_env("VBAM_LINK_NAMESPACE", g_namespace);

    Barrier b;
    Child child = StartChild(b, "rfu_child", child_main);
    bring_up(b, false);
    const double started = now_seconds();
    run_sessions(b, false);
    if (g_net.active()) {
        const double secs = now_seconds() - started;
        fprintf(stderr, "net: %.1f s, %.1f kbit/s up, %.1f kbit/s down\n", secs,
            g_latency_proxy.BytesUp() * 8 / 1000.0 / secs,
            g_latency_proxy.BytesDown() * 8 / 1000.0 / secs);
    }
    b.sync();
    close_link();
    expect_child_success(child);
#if !defined(_WIN32)
    if (strcmp(g_mode, "ipc") == 0)
        expect_no_ipc_leftovers(g_namespace);
#endif
    return 0;
}
