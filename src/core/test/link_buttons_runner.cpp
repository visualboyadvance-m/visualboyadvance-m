// Button press mode with two to four players (core/gba/linkButtons.h), without
// a commercial ROM: a small Game Boy Advance game of this test's, below, sends
// the buttons its player holds to the others over the link cable every frame,
// fills the screen with a colour for its player's number, reads the first byte
// of its battery save and, on Start, writes the second.
//
// The parent is the server. The clients are children, each a player at the
// console's speed as the frontends are. They check that their own buttons
// reach every player's game, that they get their own game's picture and save,
// and, while one of them loses the connection for longer than a client waits
// for a silent server, or leaves for good and another takes its place, that
// the others' games wait and go on.

#include <algorithm>
#include <string>
#include <vector>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#endif

#include "core/gba/gbaFlash.h"
#include "core/gba/gbaSound.h"
#include "core/gba/internal/linkButtonsInternal.h"
#include "core/gba/linkButtons.h"
#include "core/gba/linkUpnp.h"

#include "link_test_support.h"

namespace {

// The game from its code on, past the header (link_buttons_runner.s).
const uint32_t kGameCode[] = {
    0xe3a00301, 0xe3a01000, 0xe1c010b0, 0xe2802c01, 0xe1c213b4, 0xe59f10b8,
    0xe1c212b8, 0xe3a03403, 0xe3a04000, 0xe3a0940e, 0xe5d95000, 0xe5c3500c,
    0xe1d050b6, 0xe35500a0, 0x1afffffc, 0xe1d252b8, 0xe3150080, 0x1afffffc,
    0xe1d252b0, 0xe1c350b0, 0xe1d252b2, 0xe1c350b2, 0xe1d252b4, 0xe1c350b4,
    0xe1d252b6, 0xe1c350b6, 0xe2844001, 0xe5834008, 0xe1d262b8, 0xe1a07226,
    0xe2077003, 0xe5c3700d, 0xe3a08405, 0xe0875187, 0xe2855001, 0xe1c850b0,
    0xe1d253b0, 0xe1e05005, 0xe1a05b05, 0xe1a05b25, 0xe3150008, 0x12878040,
    0x15c98001, 0xe3855901, 0xe1c252ba, 0xe206700c, 0xe3570008, 0x03866080,
    0x01c262b8, 0xe1d050b6, 0xe35500a0, 0x0afffffc, 0xeaffffd6, 0x00002003,
    0x4d415253, 0x3131565f, 0x00000033,
};

// Where the game keeps what it last saw: the four players' words, its frames
// (uint32), the save's first byte and its player's number.
constexpr uint32_t kState = 0x03000000;
struct GameState {
    uint16_t word[4];
    uint32_t frames;
    uint8_t save;
    uint8_t number;
};

constexpr uint32_t kStart = 1 << 3;
constexpr uint32_t kDone = 1 << 8; // R: this player has checked all it does
// The button player `i` (0 to 3) holds: a direction.
constexpr uint32_t Held(int i) { return 0x10u << i; }

uint32_t g_buttons = 0;
// How often this player was told that the games wait for another, and that
// they go on.
int g_told_paused = 0, g_told_resumed = 0;
class PlayerHost : public TestHost {
public:
    bool ReadJoypads() override { return true; }
    uint32_t ReadJoypad(int) override { return g_buttons; }
    void ScreenMessage(const char* text) override {
        g_told_paused += strstr(text, "Another player is gone") != nullptr;
        g_told_resumed += strcmp(text, "All players reconnected.") == 0;
        TestHost::ScreenMessage(text);
    }
};
PlayerHost g_player_host;
GBA* g_gba = nullptr;
int g_players = 3;

std::string RomPath() {
    return "link_buttons_" + std::to_string(IP_LINK_PORT) + ".gba";
}

void WriteRom() {
    std::vector<uint8_t> rom(0x200, 0);
    const uint32_t branch = 0xea00002e;
    for (int i = 0; i < 4; i++)
        rom[(size_t)i] = (uint8_t)(branch >> (8 * i));
    memcpy(&rom[0xa0], "LINKBUTTONS", 11);
    for (size_t w = 0; w < sizeof(kGameCode) / 4; w++)
        for (int i = 0; i < 4; i++)
            rom[0xc0 + 4 * w + (size_t)i] = (uint8_t)(kGameCode[w] >> (8 * i));
    FILE* f = fopen(RomPath().c_str(), "wb");
    CHECK(f && fwrite(rom.data(), 1, rom.size(), f) == rom.size() && fclose(f) == 0,
        "cannot write %s", RomPath().c_str());
}

void LoadGame() {
    SetEmulatorHost(&g_player_host);
    for (uint32_t i = 0; i < 0x10000; i++)
        systemColorMap32[i] = i;
    coreOptions.saveType = GBA_SAVE_AUTO;
    g_gba = new GBA(&g_player_host);
    const int size = g_gba->CPULoadRom(RomPath().c_str());
    CHECK(size > 0, "cannot load %s", RomPath().c_str());
    g_gba->flashDetectSaveType(size);
    soundInit();
    g_gba->CPUInit("", false);
    g_gba->CPUReset();
    emulating = 1;
}

// One frame of 1/60 s, by the clock.
void Pace() {
    static double next = 0;
    const double now = now_seconds();
    if (next < now - 0.25)
        next = now;
    if (next > now)
        sleep_us((unsigned)((next - now) * 1e6));
    next += 280896.0 / 16777216.0;
}

// ---- A client ----

int g_number = 0; // the player's, 0 to 3

// Connects, or connects again; sets the player's number.
void Connect() {
    EnableLinkServer(false, 0);
    SetLinkServerHost("127.0.0.1");
    CHECK(InitLink(LINK_CABLE_SOCKET, nullptr, g_gba) == LINK_NEEDS_UPDATE, "InitLink failed");
    const double until = now_seconds() + 30;
    char message[256] = { 0 };
    for (;;) {
        const ConnectionState state = ConnectLinkUpdate(message, sizeof(message));
        if (state == LINK_OK)
            break;
        CHECK(state == LINK_NEEDS_UPDATE && now_seconds() < until, "not connected: %s", message);
        sleep_us(5000);
    }
    const char* const at = strstr(message, "as player ");
    CHECK(LinkButtonsClientActive() && at, "not in button press mode: %s", message);
    g_number = atoi(at + 10) - 1;
    CHECK(g_number >= 1 && g_number < g_players, "a bad number: %s", message);
    fprintf(stderr, "[%s] %s\n", g_role, message);
}

// A frame of the frontend's.
void Frame() {
    Pace();
    LinkButtonsClientFrame(*g_gba, false);
    CheckLinkConnection();
    CHECK(LinkButtonsClientActive(), "the link closed: %s", g_last_screen_message);
}

GameState Look() {
    uint8_t b[14];
    CHECK(LinkButtonsClientPeek(kState, sizeof(b), b), "cannot read the game: %s", g_last_screen_message);
    GameState s;
    for (int i = 0; i < 4; i++)
        s.word[i] = (uint16_t)(b[2 * i] | (b[2 * i + 1] << 8));
    s.frames = b[8] | (b[9] << 8) | (b[10] << 16) | ((uint32_t)b[11] << 24);
    s.save = b[12];
    s.number = b[13];
    return s;
}

// Every player's buttons are in this one's game, but for `ignored` ones.
bool AllThere(const GameState& s, uint32_t ignored) {
    for (int i = 0; i < 4; i++) {
        const uint16_t want = i < g_players ? (uint16_t)(0x4000 | Held(i)) : 0xffff;
        const uint16_t got = i < g_players ? (uint16_t)(s.word[i] & ~ignored) : s.word[i];
        if (got != want)
            return false;
    }
    return true;
}

// The players' games are linked, and this is this player's.
void CheckPlaying(uint8_t save) {
    g_buttons = (g_buttons & kDone) | Held(g_number);
    const double until = now_seconds() + 20;
    GameState s;
    for (;;) {
        for (int i = 0; i < 5; i++)
            Frame();
        s = Look();
        const uint32_t pixel = ((const uint32_t*)g_gba->g_pix)[241 * 80 + 120];
        if (AllThere(s, kDone | kStart) && s.number == g_number && pixel == 1u + 9u * (uint32_t)g_number)
            break;
        CHECK(now_seconds() < until, "player %d: words %04x %04x %04x %04x, number %d, frame %u, colour %u",
            g_number + 1, s.word[0], s.word[1], s.word[2], s.word[3], s.number + 1, s.frames, pixel);
    }
    CHECK(s.save == save, "player %d: the game started from another save: %02x, not %02x",
        g_number + 1, s.save, save);
}

// The save the game writes comes back to this player's cartridge.
void CheckSave() {
    g_gba->flashSaveMemory[1] = 0xff;
    g_buttons |= kStart;
    const double until = now_seconds() + 20;
    while (g_gba->flashSaveMemory[1] != 0x40 + g_number) {
        Frame();
        g_buttons &= ~(now_seconds() > until - 19.7 ? kStart : 0u);
        CHECK(now_seconds() < until, "player %d: no save came back", g_number + 1);
    }
}

// The game waits while another player is gone, for the `n`th time, then goes
// on.
void CheckPause(int n) {
    double until = now_seconds() + 30;
    while (g_told_paused < n) {
        Frame();
        CHECK(now_seconds() < until, "player %d: never told of pause %d", g_number + 1, n);
    }
    const uint32_t stopped = Look().frames;
    for (int i = 0; i < 20; i++)
        Frame();
    const uint32_t frames = Look().frames;
    CHECK(frames == stopped || g_told_resumed >= n,
        "player %d: the game ran on, %u to %u", g_number + 1, stopped, frames);
    until = now_seconds() + 30;
    while (g_told_resumed < n) {
        Frame();
        CHECK(now_seconds() < until, "player %d: never told of the end of pause %d", g_number + 1, n);
    }
}

// Tells the others that this player is done, and leaves once all are: the
// first to go pauses the others' games, which are done too.
void Finish() {
    g_buttons |= kDone;
    const double until = now_seconds() + 30;
    for (;;) {
        for (int i = 0; i < 5; i++)
            Frame();
        const GameState s = Look();
        bool all = true;
        for (int i = 1; i < g_players; i++)
            all = all && s.word[i] != 0xffff && (s.word[i] & kDone);
        if (all || g_told_paused > g_told_resumed)
            break;
        CHECK(now_seconds() < until, "player %d: the others are not done", g_number + 1);
    }
    for (int i = 0; i < 30; i++) // for the others to see it as well
        Frame();
    CloseLink();
}

void Start(Barrier& b, uint8_t save) {
    if (const char* n = getenv("VBAM_LINK_TEST_PLAYERS"))
        g_players = atoi(n);
    LoadGame();
    g_gba->SetSaveType(GBA_SAVE_SRAM);
    g_gba->flashSaveMemory[0] = save;
    b.sync(); // the server is listening
    Connect();
    CheckPlaying(save);
    CheckSave();
    CheckPlaying(save);
}

// One that stays.
void Stay(Barrier& b, uint8_t save) {
    Start(b, save);
    CheckPause(1);
    CheckPlaying(save);
    CheckPause(2);
    CheckPlaying(save);
    Finish();
}

void StayingChildA(Barrier& b) { Stay(b, 0x61); }
void StayingChildB(Barrier& b) { Stay(b, 0x62); }

// The one that goes, twice.
void GoingChild(Barrier& b) {
    Start(b, 0x63);
    // The others' checks before it.
    for (int i = 0; i < 120; i++)
        Frame();

    // The connection lost, for longer than the others would wait for a
    // silent server: back in the same game, where it was.
    const uint64_t session = LinkButtonsClientSession();
    const int number = g_number;
    const uint32_t frames = Look().frames;
    LinkButtonsClientDropConnection();
    sleep_us(6500000);
    const double until = now_seconds() + 30;
    do {
        Pace();
        LinkButtonsClientFrame(*g_gba, false);
        CheckLinkConnection();
        CHECK(LinkButtonsClientActive() && now_seconds() < until, "did not come back: %s", g_last_screen_message);
    } while (IsLinkReconnecting() || !LinkButtonsClientPoll());
    CHECK(session != 0 && LinkButtonsClientSession() == session, "another session");
    CheckPlaying(0x63);
    const uint32_t now = Look().frames;
    CHECK(g_number == number && now > frames && now < frames + 400,
        "the game did not wait: frame %u, then %u", frames, now);
    for (int i = 0; i < 120; i++)
        Frame();

    // Left for good, and another player in its place, with a save of its own.
    CloseLink();
    g_gba->CPUReset();
    g_gba->SetSaveType(GBA_SAVE_SRAM);
    g_gba->flashSaveMemory[0] = 0x64;
    sleep_us(1500000);
    Connect();
    CHECK(LinkButtonsClientSession() != session, "the session of the player who left");
    CheckPlaying(0x64);
    Finish();
}

const ChildEntry kChildren[] = {
    { "staying_a", StayingChildA },
    { "staying_b", StayingChildB },
    { "going", GoingChild },
};

// ---- The server ----

// A connection to the server that says nothing, open until the test ends.
void ConnectStray() {
    const auto stray = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in sa;
    memset(&sa, 0, sizeof(sa));
    sa.sin_family = AF_INET;
    sa.sin_port = htons((uint16_t)IP_LINK_PORT);
    sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    CHECK(connect(stray, (struct sockaddr*)&sa, sizeof(sa)) == 0, "cannot connect to the server");
}

void RunServer() {
    WriteRom();
    LoadGame();
    LinkButtonsHostConfig host;
    host.rom = RomPath();
    host.more[1].rom = RomPath(); // player 4's, named
    SetLinkButtonsHost(&host);
    EnableLinkServer(true, g_players - 1);

    Barrier barriers[3];
    std::vector<Child> children;
    for (int i = 0; i < g_players - 1; i++) {
        const ChildEntry& entry = kChildren[i == 0 ? 2 : i - 1];
        children.push_back(StartChild(barriers[i], entry.name, entry.main));
    }

    CHECK(InitLink(LINK_CABLE_SOCKET, nullptr, g_gba) == LINK_NEEDS_UPDATE, "InitLink failed: %s",
        g_last_system_message);
    char message[256] = { 0 };
    ConnectionState state = LINK_NEEDS_UPDATE;
    double until = now_seconds() + 30;
    while (!strstr(message, "port ")) {
        state = ConnectLinkUpdate(message, sizeof(message));
        CHECK(state == LINK_NEEDS_UPDATE && now_seconds() < until, "not listening: %s", message);
        sleep_us(5000);
    }
    // A connection that says nothing holds no one up.
    ConnectStray();
    for (int i = 0; i < g_players - 1; i++)
        barriers[i].sync();
    while ((state = ConnectLinkUpdate(message, sizeof(message))) == LINK_NEEDS_UPDATE) {
        CHECK(now_seconds() < until, "the players did not connect: %s", message);
        sleep_us(5000);
    }
    CHECK(state == LINK_OK, "%s", message);

    g_buttons = Held(0);
    int pauses = 0;
    bool paused = false, together = false;
    until = now_seconds() + 90;
    double last_connected = now_seconds();
    uint32_t done = 0;
    for (;;) {
        // All done and gone; or gone for longer than one goes for in between.
        if (LinkButtonsServerPlayerConnected())
            last_connected = now_seconds();
        else if (done == (1u << g_players) - 2 || now_seconds() - last_connected > 20)
            break;
        Pace();
        CHECK(now_seconds() < until, "the players did not finish");
        CheckLinkConnection();
        CHECK(GetLinkMode() != LINK_DISCONNECTED, "the link closed: %s", g_last_screen_message);
        const bool now_paused = IsLinkResuming();
        if (now_paused && !paused)
            pauses++;
        paused = now_paused;
        if (paused)
            continue;
        g_gba->emuMain(280896);
        GameState s;
        for (int i = 0; i < 4; i++)
            s.word[i] = (uint16_t)(g_gba->g_internalRAM[2 * i] | (g_gba->g_internalRAM[2 * i + 1] << 8));
        together = together || AllThere(s, 0);
        for (int i = 1; i < g_players; i++)
            if (s.word[i] != 0xffff && (s.word[i] & kDone))
                done |= 1u << i;
    }
    CloseLink();
    SetLinkButtonsHost(nullptr);
    for (const Child& child : children)
        expect_child_success(child);
    remove(RomPath().c_str());
    CHECK(together, "the server's game never had every player's buttons");
    // Two for the player who went, and as many as there were at the end.
    CHECK(pauses >= 2, "the server's game was held %d times", pauses);
    fprintf(stderr, "PASS: %d players, %d pauses\n", g_players, pauses);
}

}  // namespace

// A linked game runs at its own speed: the throttle reads as 100% and the
// speed-up button does nothing, and both are back once the link is closed.
void CheckSpeed() {
    WriteRom();
    LoadGame();
    coreOptions.throttle = 300;
    coreOptions.speedup_frame_skip = 9;
    g_buttons = 1u << 10; // the speed-up button
    auto run = [] {
        for (int i = 0; i < 30; i++)
            g_gba->GBAEmulateFrame(280896);
    };
    run();
    CHECK(coreOptions.speedup, "the speed-up button does nothing without a link");
    CHECK(coreOptions.EffectiveThrottle() == 300, "the throttle is not the user's without a link");
    coreOptions.linked = true;
    run();
    CHECK(!coreOptions.speedup, "the speed-up button works while linked");
    CHECK(coreOptions.EffectiveThrottle() == 100 && coreOptions.throttle == 300,
        "linked, the throttle is %u and the user's %u", (unsigned)coreOptions.EffectiveThrottle(),
        (unsigned)coreOptions.throttle);
    coreOptions.linked = false;
    run();
    CHECK(coreOptions.speedup && coreOptions.EffectiveThrottle() == 300,
        "the user's speed is not back after the link");
    remove(RomPath().c_str());
    printf("PASS: speed\n");
}

int main(int argc, char** argv) {
    bool speed = false;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--speed") == 0)
            speed = true;
        if (strcmp(argv[i], "--players") == 0 && i + 1 < argc)
            set_env("VBAM_LINK_TEST_PLAYERS", argv[++i]);
    }
    if (const char* n = getenv("VBAM_LINK_TEST_PLAYERS"))
        g_players = atoi(n);
    CHECK(g_players >= 2 && g_players <= 4, "--players is 2 to 4");

    // As link_socket_runner's: a port of this run's, which the children take
    // from the environment.
    const char* port = getenv("VBAM_LINK_TEST_PORT");
    if (port && *port) {
        IP_LINK_PORT = (uint16_t)atoi(port);
    } else {
        IP_LINK_PORT = FreeLinkTestPort(test_pid());
        set_env("VBAM_LINK_TEST_PORT", std::to_string(IP_LINK_PORT).c_str());
    }
    IP_LINK_BIND_ADDRESS = "127.0.0.1";
    link_upnp::SetEnabled(false);
#ifndef _WIN32
    signal(SIGPIPE, SIG_IGN);
#endif
    arm_watchdog(120);
    RunChildIfAsked(argc, argv, kChildren, sizeof(kChildren) / sizeof(kChildren[0]));
    if (speed)
        CheckSpeed();
    else
        RunServer();
    return 0;
}
