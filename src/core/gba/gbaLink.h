#ifndef VBAM_CORE_GBA_GBALINK_H_
#define VBAM_CORE_GBA_GBALINK_H_

#include <cstdint>
#include <string>

class GB;
class GBA;

#if defined(NO_LINK)
#error "This file should not be included with NO_LINK."
#endif  // defined(NO_LINK)

extern uint16_t IP_LINK_PORT;

extern std::string IP_LINK_BIND_ADDRESS;

/**
 * Directory used to hold the on-disk state of the IPC (same-machine) link.
 *
 * On Android this is the whole shared mapping (Bionic has no POSIX shared
 * memory to name, so the segment has to be a file somewhere every instance
 * can reach). On other POSIX systems it holds the flock(2) liveness/init
 * lock files that pair with the named shm/semaphores. Leave it empty to let
 * the core pick a location ($VBAM_LINK_DIR, then a world-reachable default);
 * set it before InitLink() to override.
 */
extern std::string LOCAL_LINK_DIR;

/**
 * Link modes to be passed to InitLink
 */
enum LinkMode {
    LINK_DISCONNECTED,
    LINK_CABLE_IPC,
    LINK_CABLE_SOCKET,
    LINK_RFU_IPC,
    LINK_RFU_SOCKET,
    LINK_GAMECUBE_DOLPHIN,
    LINK_GAMEBOY_IPC,
    LINK_GAMEBOY_SOCKET
};

/**
 * State of the connection attempt
 */
enum ConnectionState { LINK_OK,
    LINK_ERROR,
    LINK_NEEDS_UPDATE,
    LINK_ABORT };

/**
 * Initialize GBA linking
 *
 * @param mode Device to emulate, plugged to the GBA link port.
 * @param gb, gba The emulators whose game this is a link of, which stay until
 *        it is closed: whichever has a game loaded. A button press client
 *        needs them, to send their game's battery save and take it back.
 * @return success
 */
extern ConnectionState InitLink(LinkMode mode, GB* gb = nullptr, GBA* gba = nullptr);

/**
 * Update a link connection request
 *
 * @param message Information message
 * @param size Maximum message size
 */
extern ConnectionState ConnectLinkUpdate(char* const message, size_t size);

/**
 * Get the currently enabled link mode
 *
 * @return link mode
 */
extern LinkMode GetLinkMode();

/**
 * Is a network session that dropped reconnecting? The client connects to the
 * server again and the server waits for its players, from
 * CheckLinkConnection(), until CloseLink(); GetLinkMode() meanwhile says
 * LINK_DISCONNECTED, as the games run unlinked.
 */
extern bool IsLinkReconnecting();

/**
 * Is a network session's dropped connection being resumed? The session
 * stays open (GetLinkMode() keeps its mode) and nothing the games sent is
 * lost, but the emulation must hold meanwhile: run no frames, and call
 * CheckLinkConnection() once a frame, which drives the resume. If the
 * session cannot be resumed, it reconnects (IsLinkReconnecting()).
 */
extern bool IsLinkResuming();

/**
 * The mode of the open link session: GetLinkMode(), or while the session
 * reconnects, the mode it reconnects in.
 */
extern LinkMode GetOpenLinkMode();

/**
 * Is another player in the open link session? A network session has one from
 * its start, and while it reconnects; an IPC session is open with nobody else
 * in it until another emulator joins, and again once the others have left.
 */
extern bool LinkHasOtherPlayer();

/**
 * Is this instance going to host a LAN link server?
 *
 * @param enabled Server mode
 * @param numSlaves Number of expected clients
 */
extern void EnableLinkServer(bool enable, int numSlaves);

/**
 * The rollback link (doc/link-rollback.md): a server on the network offers
 * it in its banner, and the clients take it. Each game then runs on its own
 * machine without waiting for the others' transfers, going back and running
 * its frames again when it guessed one wrong.
 */
extern void SetLinkRollback(bool enable);
extern bool GetLinkRollback();

// Linked in rollback mode, this thread's link.
extern bool LinkRollbackActive();

// Runs a frame of a game linked in rollback mode, through the rollback link
// (GBA::GBAEmulate() and GB::gbEmulate() call it), by the console's
// GBAEmulateFrame() or gbEmulateFrame().
extern void LinkRollbackFrame(GBA& gba, int ticks);
extern void LinkRollbackFrame(GB& gb, int ticks);

// A frontend with time to spare before the next frame of a game linked in
// rollback mode (its pacing) spends it here instead of sleeping: the link
// takes in what the other side sends as it arrives, and answers it, running
// frames again, at once, where the next frame call would only get to it up
// to a frame later, which each round trip of the two games' exchanges would
// take longer by. Returns after about `ms` milliseconds; sleeps them when
// not linked in rollback mode.
extern void LinkRollbackIdle(int ms);

struct LinkRollbackStats {
    int64_t frames = 0;          // frames run, not counting those run again
    int64_t rollbacks = 0;       // times it went back
    int64_t frames_replayed = 0; // frames run again
    int64_t max_depth = 0;       // the most frames gone back at once
    int64_t waits = 0;           // frame calls that waited on the other side
    int64_t wait_ms = 0;         // and how long, in all
    int64_t catch_ups = 0;       // frames run more (silently) to keep up with the other side
    int64_t transfers = 0;       // transfers the master started
    int64_t wrong_guesses = 0;   // the slave's words the master guessed wrong
    // Changes that came for a time taken for final here: never any.
    int64_t late_changes = 0;
    int64_t hints = 0;           // guesses changed for the slave's word in another history
    double rtt_ms = 0;           // the round trip, as measured
    int window = 0;              // frames it may run past the final history
    double ahead = 0;            // frames this side is ahead of the other
    double unconfirmed = 0;      // frames of the history that may still change
    int64_t final_frames = 0;    // frames 0 to this (not included) can no longer change
};

// The rollback link's figures so far; false if not linked in rollback mode.
extern bool GetLinkRollbackStats(LinkRollbackStats* stats);

// For tests: called after each frame the rollback link runs, run again
// included, with the frame's number; the last run of a frame is its final
// one once it is below LinkRollbackStats::final_frames. Null to stop.
typedef void (*LinkRollbackFrameHook)(int64_t frame);
extern void SetLinkRollbackFrameHook(LinkRollbackFrameHook hook);

/**
 * Should speed hacks be used?
 *
 * @param enabled Speed hacks
 */
extern void EnableSpeedHacks(bool enable);

/**
 * Set the host to connect to when in socket mode
 *
 * @return false if the address is invalid
 */
extern bool SetLinkServerHost(const char* host);

/**
 * Set the ports of the Dolphin host, before InitLink() (Dolphin's own by
 * default; for tests).
 */
extern void SetJoyBusPorts(uint16_t port, uint16_t clock_port);

/**
 * Get the host relevant to context
 *
 * If in lan server mode, returns the external IP adress
 * If in lan client mode, returns the IP adress of the host to connect to
 * If in gamecube mode, returns the IP adress of the dolphin host
 *
 * @return false on error
 */
extern bool GetLinkServerHost(char* const host, size_t size);

/**
 * Set the value in milliseconds of the link's peer waits (500 by default;
 * for tests).
 *
 * @param value timeout
 */
extern void SetLinkTimeout(int value);

/**
 * Verify that the link between the emulators is still active, and drive the
 * reconnect of a dropped network session (call once a frame while
 * GetOpenLinkMode() is not LINK_DISCONNECTED)
 */
extern void CheckLinkConnection();

/**
 * Set the current link mode to LINK_DISCONNECTED
 */
extern void CloseLink();

/**
 * Get the id of the player of this VBA instance
 *
 * @return id -1 means disconnected, 0 means master, > 0 means slave
 */
extern int GetLinkPlayerId();

/**
 * Start a link transfer
 *
 * @param siocnt the value of SIOCNT to be written
 */
extern void StartLink(GBA& gba, uint16_t siocnt);
// True when the active link driver itself drives the Normal-mode transfer
// this SIOCNT write starts (currently only the wireless adapter in
// Normal-32, whose emulated adapter is the far end). The caller skips the
// stand-alone cycle-accurate completion event in that case; every other
// configuration -- no driver, cable drivers, RFU in Normal-8 -- behaves as
// a dangling cable and takes the stand-alone path.
extern bool LinkOwnsNormalSio(GBA& gba, uint16_t siocnt);

/**
 * Whether this GBA's SI is the grounded one of a cable with others on it, the
 * first player's: what it gets in a normal mode transfer is 0
 */
extern bool LinkGroundsNormalInput();

/**
 * Start a general purpose link transfer
 *
 * @param rcnt the value of RCNT to be written
 */
extern void StartGPLink(GBA& gba, uint16_t rcnt);

/**
 * Emulate the linked device
 */
extern void LinkUpdate(GBA& gba, int);

/**
 * Clean up IPC shared memory
 */
extern void CleanLocalLink();

/**
 * What a link observer sees of one GBA's side of a cable session: the
 * game's writes to the link registers, and each transfer the link
 * completes. `clock` is the emulated time in cycles that LinkUpdate() has
 * been given since the observer was set (the core reports time to the link
 * only through LinkUpdate(), so a write lands at the clock of the last
 * update before it). For the link tests' capture and replay
 * (src/core/test/emerald_link_runner.cpp); no frontend sets one.
 */
enum LinkObservedKind {
    LINK_OBSERVED_WRITE,  // addr: COMM_SIOCNT, COMM_SIODATA8 or COMM_RCNT
    LINK_OBSERVED_COMMIT, // value: SIOCNT; multi: SIOMULTI0-3
    // Game Boy link (gbStartLink / gbLinkUpdate): value is the byte sent,
    // multi[0] the byte received; for an exchange, addr is 1 when the peer
    // answered and 0 when the link timed out. The GB core gives the link no
    // time, so `clock` stays 0: an observer keeps its own.
    LINK_OBSERVED_GB_EXCHANGE, // this side clocked the byte (internal clock)
    LINK_OBSERVED_GB_RECEIVE,  // the peer clocked it (external clock)
};
struct LinkObservation {
    LinkObservedKind kind;
    uint64_t clock;
    uint16_t addr;
    uint16_t value;
    uint16_t multi[4];
};
typedef void (*LinkObserver)(const LinkObservation& event);
// nullptr stops observing; setting one also restarts the clock at 0.
extern void SetLinkObserver(LinkObserver observer);
extern uint64_t GetLinkObserverClock();
// The core reports SIODATA8 writes here (StartLink and StartGPLink see the
// other two registers themselves).
extern void LinkObserveWrite(GBA& gba, uint16_t addr, uint16_t value);

/**
 * For the link tests: how many of the socket link's connected sockets there
 * are, and how many of them send without Nagle's delay (TCP_NODELAY), which
 * every one must: the link's frames are tiny and a reply waits on each.
 */
extern void GetLinkSocketNoDelay(int* sockets, int* nodelay);

/**
 * Append the current VBA ID to a filemane
 *
 * @param Input filename to complete
 * @return completed filename
 */

extern const char* MakeInstanceFilename(const char* Input);

#define JOYCNT_RESET 1
#define JOYCNT_RECV_COMPLETE 2
#define JOYCNT_SEND_COMPLETE 4
#define JOYCNT_INT_ENABLE 0x40

#define LINK_PARENTLOST 0x80

#define UNSUPPORTED -1
#define MULTIPLAYER 0
#define NORMAL8 1
#define NORMAL32 2 // wireless use normal32 also
#define UART 3
#define JOYBUS 4
#define GP 5
#define INFRARED 6 // Infrared Register at 4000136h

#define RFU_INIT 0
#define RFU_COMM 1
#define RFU_SEND 2
#define RFU_RECV 3

#define RF_RECVCMD \
    0x278 // Unknown, Seems to be related to Wireless Adapter(RF_RCNT or armMode/CPSR or CMD
// sent by the adapter when RF_SIOCNT=0x83 or when RCNT=0x80aX?)
#define RF_CNT 0x27a // Unknown, Seems to be related to Wireless Adapter(RF_SIOCNT?)

typedef struct {
    uint8_t len; // data len in 32bit words
    uint8_t gbaid; // source id
    uint32_t time; // linktime
    uint32_t data[255];
} rfu_datarec;

// The Game Boy serial port's state on the link, which the GB core keeps
// up to date (gbLinkFlags()).
struct GbLinkFlags {
    uint8_t sio_sc = 0;      // SC as the last transfer started
    bool reset = true;       // the game was reset: its next SC write starts over
    bool waiting = false;    // a transfer is armed
    bool first_time = true;  // the next external-clock transfer is the first
};
extern GbLinkFlags& gbLinkFlags();
extern void gbInitLink();
extern uint8_t gbStartLink(uint8_t b);
extern uint16_t gbLinkUpdate(uint8_t b, int gbSerialOn);
// The Game Boy core's time for the socket link's lockstep: half machine
// cycles emulated (the same at either CPU speed), and whether the serial
// port is listening (a transfer armed on the external clock).
extern void gbLinkTick(int half_cycles, bool listening);

/**
 * The Game Boy socket link, as the game arms a transfer on the external
 * clock: takes the other side's transfer if one is waiting.
 * @param b The byte this game sends
 * @param out The byte it receives
 * @return True if a transfer was taken
 */
extern bool gbLinkListenNow(uint8_t b, uint8_t* out);
// A link that goes by the emulated time alone: in rollback mode
// (internal/linkRollbackGB.h), and with a Four Player Adapter
// (internal/gbFourPlayer.h). It has these instead of the above: a transfer
// begins, its last bit is through (false: it goes on for a while), and the
// time the game has run (true: the other side clocked a byte in).
extern bool gbLinkTimed();
extern void gbLinkTimedStart(uint8_t b, int half_cycles);
extern bool gbLinkTimedFinish(uint8_t* out);
extern bool gbLinkTimedTick(int half_cycles, bool listening, uint8_t b, uint8_t* out);

/**
 * The same-machine Game Boy link is a Four Player Adapter, for up to four
 * games made for one, and not the cable, for two (before InitLink(), and the
 * same for all of them). Button press mode's games are linked so where there
 * are more than two.
 */
extern void SetLinkGBAdapter(bool enable);
extern void gbInitLinkIPC();
extern uint8_t gbStartLinkIPC(uint8_t b);
extern uint16_t gbLinkUpdateIPC(uint8_t b, int gbSerialOn);

extern void BootLink(int m_type, const char* host, bool m_hacks, int m_numplayers);

/**
 * Links of their own, for emulators in other threads of this process: the
 * link functions above act on the link of the calling thread, which is the
 * process's own link unless a LinkScope on the thread has given it another.
 * Button press mode runs the other player's game so (linkButtons.cpp).
 */
class Link;
extern Link* NewLink();
extern void DeleteLink(Link* link);

class LinkScope {
public:
    explicit LinkScope(Link* link);
    ~LinkScope();
    LinkScope(const LinkScope&) = delete;
    LinkScope& operator=(const LinkScope&) = delete;

private:
    Link* previous_;
};

#endif // VBAM_CORE_GBA_GBALINK_H_
