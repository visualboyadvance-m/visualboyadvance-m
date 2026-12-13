// Two-process harness for the Wireless Adapter (RFU) link, without a ROM.
//
// Usage: link_rfu_runner --mode ipc|socket [--latency-ms <ms>]
//                        [--pause-ms <ms>] [--rounds <n>]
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
// link_socket_runner (link_latency_proxy.h).
//
// The adapter's emulation answers by when the partner's data arrived, so
// the words that come back are not the same from run to run; the packets
// that cross are, and that is what is checked.

#if defined(_WIN32)
#include <winsock2.h>
#endif

#include "link_test_support.h"
#include "link_latency_proxy.h"

#include <vector>

static const char* g_mode = "ipc";
static unsigned g_latency_ms = 0;
static unsigned g_pause_ms = 0;
static int g_rounds = 240;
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

static void step(int ticks) {
    CHECK(GetLinkMode() == rfu_mode(), "the link dropped (mode %d)",
        (int)GetLinkMode());
    CHECK(now_seconds() < g_deadline, "the session timed out");
    LinkUpdate(ticks);
    g_ticks += (uint64_t)ticks;
}

// One 32-bit transfer with the adapter: the word the game clocks out, the
// word that comes back once the adapter completes it.
static uint32_t xfer(uint32_t out, uint16_t cnt) {
    io_write16(COMM_SIODATA32_L, (uint16_t)out);
    io_write16(COMM_SIODATA32_H, (uint16_t)(out >> 16));
    StartLink(cnt);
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
    xfer(0xB0BB8001, kCntInternal);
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
        if (g_latency_ms)
            CHECK(g_latency_proxy.Start((uint16_t)(IP_LINK_PORT - 10000),
                      IP_LINK_PORT, g_latency_ms),
                "cannot start the latency proxy");
        b.sync(); // listening: the client may connect
    } else {
        b.sync(); // a forked child is up before the server listens
        EnableLinkServer(false, 0);
        CHECK(SetLinkServerHost("127.0.0.1"), "SetLinkServerHost failed");
        if (g_latency_ms)
            IP_LINK_PORT = (uint16_t)(IP_LINK_PORT - 10000);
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
    b.sync();
}

static void parent_session(Barrier& b) {
    g_deadline = now_seconds() + 100.0;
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
    while (round < g_rounds || next_answer < g_rounds) {
        const uint64_t frame = g_ticks;
        if (round < g_rounds) {
            CHECK(round - next_answer <= kMaxLeadFrames,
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
        }
        if ((round & 7) == 0)
            cmd(0x11);
        end_frame(frame);
    }
    fprintf(stderr, "parent: %d packets each way crossed\n", g_rounds);
}

static void child_session(Barrier& b) {
    g_deadline = now_seconds() + 100.0;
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
    cmd(0x27);
    while (next < g_rounds) {
        const uint64_t frame = g_ticks;
        if (g_pause_ms && !paused && next == g_rounds / 2) {
            // Mid-session, nothing emulated: the parent must hold.
            paused = true;
            fprintf(stderr, "child: pausing %u ms at packet %d\n", g_pause_ms,
                next);
            sleep_us(g_pause_ms * 1000);
            g_deadline += g_pause_ms / 1000.0;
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
        cmd(0x25, { kChildTag | (uint32_t)n, ~(uint32_t)n * 3u });
        end_frame(frame);
    }
    fprintf(stderr, "child: %d packets each way crossed\n", g_rounds);
}

static void child_main(Barrier& b) {
    bring_up(b, true);
    child_session(b);
    b.sync(); // both done; the barrier keeps the link's clock going
    CloseLink();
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
            g_latency_ms = (unsigned)atoi(argv[++i]);
        else if (strcmp(argv[i], "--pause-ms") == 0 && i + 1 < argc)
            g_pause_ms = (unsigned)atoi(argv[++i]);
        else if (strcmp(argv[i], "--rounds") == 0 && i + 1 < argc)
            g_rounds = atoi(argv[++i]);
    }
    const char* lat = getenv("VBAM_LINK_TEST_LATENCY_MS");
    if (lat && *lat)
        g_latency_ms = (unsigned)atoi(lat);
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
#ifndef _WIN32
    signal(SIGPIPE, SIG_IGN);
#endif
    arm_watchdog(150);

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
    RunChildIfAsked(argc, argv, kChildren, sizeof(kChildren) / sizeof(kChildren[0]));

    if (strcmp(g_mode, "ipc") != 0 && strcmp(g_mode, "socket") != 0) {
        fprintf(stderr, "usage: %s --mode ipc|socket [--latency-ms <ms>] "
                        "[--pause-ms <ms>] [--rounds <n>]\n", argv[0]);
        return 2;
    }
    CHECK(!g_latency_ms || strcmp(g_mode, "socket") == 0,
        "--latency-ms needs --mode socket");
    set_env("VBAM_LINK_TEST_RFU_MODE", g_mode);
    char buf[16];
    snprintf(buf, sizeof(buf), "%u", g_pause_ms);
    set_env("VBAM_LINK_TEST_PAUSE_MS", buf);
    snprintf(buf, sizeof(buf), "%d", g_rounds);
    set_env("VBAM_LINK_TEST_ROUNDS", buf);
    snprintf(buf, sizeof(buf), "%u", g_latency_ms);
    set_env("VBAM_LINK_TEST_LATENCY_MS", buf);
    snprintf(g_namespace, sizeof(g_namespace), "r%x", (unsigned)test_pid());
    set_env("VBAM_LINK_NAMESPACE", g_namespace);

    Barrier b;
    Child child = StartChild(b, "rfu_child", child_main);
    bring_up(b, false);
    parent_session(b);
    b.sync();
    CloseLink();
    expect_child_success(child);
#if !defined(_WIN32)
    if (strcmp(g_mode, "ipc") == 0)
        expect_no_ipc_leftovers(g_namespace);
#endif
    return 0;
}
