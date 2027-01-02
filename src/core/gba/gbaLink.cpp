#include "core/gba/gbaLink.h"
#include "core/base/maybe_unused.h"

// This file was written by denopqrihg
// with major changes by tjm

#if defined(NO_LINK)
#error "This file should not be compiled with NO_LINK."
#endif  // defined(NO_LINK)

// Classic Mac OS (Retro68): one emulator per machine in practice, no shared
// memory, process-shared semaphores or lock files between applications.
// There is no IPC (same-machine) link there; the network link runs on SFML's
// sockets, which sit on MacTCP on that platform. The IPC code still compiles
// (the GB/RFU paths reference its semaphores) on a process-local stand-in,
// but InitIPC() refuses to start a session.
#if defined(macintosh)
#define VBAM_LINK_NO_IPC 1
#endif

#if defined(_WIN32)

#include <winsock2.h>
#include <windows.h>
// timeBeginPeriod/timeEndPeriod; not pulled in by windows.h under
// WIN32_LEAN_AND_MEAN (which the MSVC toolchain file defines globally).
#include <mmsystem.h>

#elif defined(VBAM_LINK_NO_IPC)

#include <errno.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#include <stdint.h>

#if defined(VBAM_RETRO68_PTHREADS)

// newlib there has neither clock_gettime() nor nanosleep(); pthreads-retro68
// has both, CLOCK_MONOTONIC on Microseconds() and a nap that lets its other
// threads run.
#include <pthread.h>

#else  // !defined(VBAM_RETRO68_PTHREADS)

#include "../../../third_party/sfml/include/SFML/System/Clock.hpp"
#include "../../../third_party/sfml/include/SFML/System/Sleep.hpp"
#include "../../../third_party/sfml/include/SFML/System/Time.hpp"

// newlib there has neither clock_gettime() nor nanosleep(); the link's
// waits and timestamps only need a monotonic clock and a nap, which SFML
// provides on top of the Time Manager.
#ifndef CLOCK_MONOTONIC
#define CLOCK_MONOTONIC 4
#endif
#ifndef CLOCK_REALTIME
#define CLOCK_REALTIME 1
#endif

static int clock_gettime(int, struct timespec* ts)
{
    static const sf::Clock epoch;
    const int64_t us = epoch.getElapsedTime().asMicroseconds();
    ts->tv_sec = (time_t)(us / 1000000);
    ts->tv_nsec = (long)((us % 1000000) * 1000);
    return 0;
}

static int nanosleep(const struct timespec* req, struct timespec* rem)
{
    sf::sleep(sf::microseconds((int64_t)req->tv_sec * 1000000 + req->tv_nsec / 1000));
    if (rem) {
        rem->tv_sec = 0;
        rem->tv_nsec = 0;
    }
    return 0;
}

#endif  // defined(VBAM_RETRO68_PTHREADS)

// The link semaphores, process-local (one emulator thread uses them: no
// atomics needed).
struct link_sem_t {
    int32_t count;
};

#define LINK_SEM_FAILED ((link_sem_t*)-1)

static inline int link_sem_trywait(link_sem_t* s)
{
    if (s->count > 0) {
        s->count--;
        return 0;
    }
    errno = EAGAIN;
    return -1;
}

static inline int link_sem_post(link_sem_t* s)
{
    s->count++;
    return 0;
}

#else  // !defined(_WIN32) && !defined(VBAM_LINK_NO_IPC)

#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <semaphore.h>
#include <sys/file.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#if defined(__ANDROID__)
// Bionic has no POSIX shared memory at all (there is no shm_open()/
// shm_unlink()), and its named semaphores are declared but unimplemented:
// <semaphore.h> carries the comment "These aren't actually implemented."
// above sem_open()/sem_close()/sem_unlink(), which always fail with ENOSYS.
// The Android IPC backend further down replaces both with a file-backed
// shared mapping holding process-shared unnamed semaphores.
#include <limits.h>
#endif  // defined(__ANDROID__)

// The IPC (same-machine) link keeps its whole session in one MAP_SHARED
// mapping of a regular file, with the semaphores inside the mapping, on
// platforms where named POSIX IPC is unavailable or unusable:
//  - Android: Bionic has no shm_open() and its sem_open() is a stub.
//  - macOS: an App Sandboxed process may only shm_open()/sem_open() names
//    prefixed by an application-group identifier (which also has to fit
//    PSHMNAMLEN/PSEMNAMLEN, 31 bytes), and named shm objects otherwise
//    persist until reboot. A regular file in a directory every instance
//    can reach (the sandbox container's $TMPDIR, or /tmp) sidesteps both.
// Everywhere else (Linux, the BSDs) the named-object backend stays.
#if defined(__ANDROID__) || defined(__APPLE__)
#define VBAM_LINK_FILE_SHM 1
#endif

#include <stdint.h>

// The link semaphores (linksync[], link_doorbell[], linkmem_lock).
//
// macOS never blocks in a semaphore: it has no sem_timedwait(), so every
// timed wait below is already a sem_trywait() + 0.2 ms nanosleep poll (see
// WaitForSingleObject). Since only trywait/post are ever needed, the
// file-backed backend implements them as a plain atomic counter living in
// the shared mapping -- process-shared by construction, with none of the
// naming/entitlement constraints of sem_open() and no dependency on
// sem_init(pshared), which macOS does not implement either.
//
// Every other POSIX build keeps the real sem_t, either sem_open()ed by
// name (Linux, BSD) or sem_init()ed inside the shared mapping (Android).
#if defined(__APPLE__)
struct link_sem_t {
    volatile int32_t count;
};

#define LINK_SEM_FAILED ((link_sem_t*)-1)

static inline void link_sem_init(link_sem_t* s, int value)
{
    __atomic_store_n(&s->count, (int32_t)value, __ATOMIC_RELEASE);
}

static inline int link_sem_trywait(link_sem_t* s)
{
    int32_t v = __atomic_load_n(&s->count, __ATOMIC_ACQUIRE);
    while (v > 0) {
        if (__atomic_compare_exchange_n(&s->count, &v, v - 1, false,
                __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))
            return 0;
        // v now holds the value that beat us; loop while there is a token.
    }
    errno = EAGAIN;
    return -1;
}

static inline int link_sem_post(link_sem_t* s)
{
    __atomic_fetch_add(&s->count, 1, __ATOMIC_RELEASE);
    return 0;
}
#else
typedef sem_t link_sem_t;
#define LINK_SEM_FAILED SEM_FAILED
#define link_sem_trywait sem_trywait
#define link_sem_post sem_post
#endif

#endif  // defined(_WIN32)

#include <atomic>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <random>
#include <string>

#include "../../../third_party/sfml/include/SFML/Network.hpp"

#if defined(__has_include)
#if __has_include(<libintl.h>)
#define VBAM_LINK_HAVE_LIBINTL 1
#endif
#else
#define VBAM_LINK_HAVE_LIBINTL 1
#endif

#if defined(VBAM_LINK_HAVE_LIBINTL)
#include <libintl.h>
#else
// No gettext (Retro68): the link's messages stay in English.
#define gettext(x) (x)
#endif
#define _(x) gettext(x)

#include "core/base/message.h"
#include "core/base/port.h"
#include "core/base/thread_local.h"
#include "core/base/version.h"
#include "core/gb/gb.h"
#include "core/gba/gba.h"
#include "core/gba/gbaCpu.h"
#include "core/gba/internal/gbaLinkStream.h"
#include "core/gba/internal/linkBanner.h"
#include "core/gba/internal/linkButtonsInternal.h"
#include "core/gba/internal/linkNormal.h"
#include "core/gba/internal/linkRollback.h"
#include "core/gba/internal/linkRollbackCable.h"
#include "core/gba/internal/linkRollbackGB.h"
#include "core/gba/internal/linkRollbackGB4.h"
#include "core/gba/internal/linkRollbackRfu.h"
#include "core/gba/linkButtons.h"
#include "core/gba/internal/gbaSockClient.h"
#include "core/gba/linkUpnp.h"

#ifdef _MSC_VER
#if __STDC_WANT_SECURE_LIB__
#define snprintf sprintf_s
#else
#define snprintf _snprintf
#endif
#endif

#ifdef UPDATE_REG
#undef UPDATE_REG
#endif

// The process's link settings, which every link takes.
uint16_t IP_LINK_PORT = 5738;

std::string IP_LINK_BIND_ADDRESS = "*";

// Directory holding the on-disk files backing the IPC (same-machine) link:
// the whole shared mapping on Android and macOS (see LinkFileShmPath()) and
// the flock(2) liveness/init lock files on other POSIX systems (see
// LinkLockFilePath()). A frontend that knows a better location (an Android
// app's own cache dir, say) can set this before InitLink(); when it is
// empty a location is derived automatically.
std::string LOCAL_LINK_DIR;

// A link: everything below, to the end of the class, is one link's, and the
// link functions of gbaLink.h act on the calling thread's (CurrentLink(), at
// the end of the file). The process has one, for the frontend's emulator; a
// LinkScope gives a thread another, for an emulator of its own that links
// with it (button press mode's player 2, linkButtons.cpp). Its members were
// this file's globals, and are left unindented as they were.
class Link {
public:
// The GBA on this end of the link. The GBA's calls into the link
// (StartLink(), StartGPLink(), LinkOwnsNormalSio(), LinkUpdate()) make it
// the target while a link is open: the link has one GBA, and other GBAs on
// the thread, with no link, leave it alone.
GBA* g_linkGBA = nullptr;

// Its I/O registers. Before a GBA with a game has called in, register work
// started by the frontend lands in a scratch copy.
uint8_t io_scratch[0x400];
uint8_t* LinkIoMem()
{
    return g_linkGBA && g_linkGBA->g_ioMem ? g_linkGBA->g_ioMem : io_scratch;
}

#define UPDATE_REG(address, value) WRITE16LE(((uint16_t*)&LinkIoMem()[address]), value)

int vbaid = 0;
// What MakeInstanceFilename() returned last.
std::string instance_filename;
const char* MakeInstanceFilename(const char* Input)
{
    if (vbaid == 0) {
        return Input;
    }

    const std::string input = Input;
    const size_t dot = input.rfind('.');
    instance_filename = input.substr(0, dot) + "-" + std::to_string(vbaid + 1);
    if (dot != std::string::npos)
        instance_filename += input.substr(dot);
    return instance_filename.c_str();
}

enum {
    SENDING = 0,
    RECEIVING = 1
};

enum siocnt_lo_32bit {
    SIO_INT_CLOCK = 0x0001,
    SIO_INT_CLOCK_SEL_2MHZ = 0x0002,
    SIO_TRANS_FLAG_RECV_ENABLE = 0x0004,
    SIO_TRANS_FLAG_SEND_DISABLE = 0x0008,
    SIO_TRANS_START = 0x0080,
    SIO_TRANS_32BIT = 0x1000,
    SIO_IRQ_ENABLE = 0x4000
};

// If disabled, gba core won't call any (non-joybus) link functions
bool gba_link_enabled = false;

bool speedhack = true;

// Transfer-start doorbell, one per slot (see LinkAheadThrottleStep and the
// ring in StartCableIPC). The master publishes a new transfer by bumping
// linkmem->numtransfers, which peers only ever POLL -- there is no wakeup at
// transfer start (the linksync tokens signal data readiness later in the
// exchange). A peer napping in the ahead-throttle is therefore deaf to a
// transfer it is needed for until its nap quantum expires: >= 1 ms on
// Windows (Sleep(1)), which at a transfer-dense screen (FFTA link menus,
// ~27 transfers/frame) gates the master's rendezvous ~14-16x per frame --
// the measured 60->37 fps collapse that sets in once audio pacing engages.
// The doorbell makes the nap interruptible: the master rings every live
// peer when it publishes a transfer, and the throttle nap waits on the
// bell instead of sleeping blind. Best-effort: creation failure just
// leaves the old blind sleep.
#if (defined __WIN32__ || defined _WIN32)
HANDLE link_doorbell[4];
#else
VBAM_MAYBE_UNUSED link_sem_t* link_doorbell[4];
#endif
int link_doorbell_self = -1;

#define LOCAL_LINK_NAME "VBA link memory"

// The byte a peer sends to announce it is leaving. inbuffer/outbuffer are
// plain char, which is *unsigned* on ARM -- so on Android/AArch64 comparing
// a received byte against -32 is always false and a clean disconnect would
// never be recognized. Compare the byte value instead of the char.
static constexpr uint8_t kLinkGoodbyeByte = 0xe0;  // (uint8_t)-32

// The byte tagging a General-Purpose-mode (RCNT GPIO) state frame on the
// cable socket protocol: 4 bytes {4, kLinkGpByte, RCNT lo, RCNT hi}.
// Length 4 is already accepted by every frame-length check, and 0xe1 is
// distinct from every other live byte-1 value (tspeed 0-3, linkid << 2
// in {4, 8, 12}, and the goodbye marker above).
static constexpr uint8_t kLinkGpByte = 0xe1;

// The byte tagging a normal mode transfer from the master, on that protocol:
// 16 bytes {16, kLinkNormalByte, mode (link_normal::Mode()), 0, int32 gap, uint32
// word, uint16 x 2 the other slaves' words in the last multiplayer transfer}.
static constexpr uint8_t kLinkNormalByte = 0xe2;
static constexpr uint8_t kLinkNormalSize = 16;

#if defined(_WIN32)

// linksync[] are named SEMAPHORES on every platform: the cable path posts
// counted tokens (ReleaseSemaphore with trgbas - 1) for up to 4 players.
// The RFU and GB IPC paths, however, signal them through the event-style
// SetEvent/ResetEvent names, matching the POSIX sem_t shims below. Win32's
// real SetEvent()/ResetEvent() fail with ERROR_INVALID_HANDLE on a
// semaphore handle -- silently -- so on Windows every one of those peer
// wake-ups was lost and the other side's WaitForSingleObject always ran to
// its full timeout: the link crawled at timer-tick speed while the POSIX
// builds ran normally. Route the names onto semaphore operations instead.
void LinkSemSignal(HANDLE s)
{
    // Fails harmlessly at the max count (4): "event already set".
    ReleaseSemaphore(s, 1, NULL);
}

void LinkSemDrain(HANDLE s)
{
    while (WaitForSingleObject(s, 0) == WAIT_OBJECT_0) {
    }
}

#define SetEvent LinkSemSignal
#define ResetEvent LinkSemDrain

// The link paths sleep and wait in ~1 ms units: Sleep(1) in the ahead
// throttle, 1 ms semaphore timeouts in the RFU/GB lockstep. At the default
// ~15.6 ms Windows scheduler tick each of those quantizes up an order of
// magnitude, so a wait that should cost 1 ms costs a whole tick and the
// linked game slows to a crawl. Hold the 1 ms multimedia timer resolution
// for the life of the link session (matches the 0.2 ms nanosleep polls the
// POSIX builds get natively).
bool link_timer_period_raised = false;

void LinkRaiseTimerResolution()
{
    if (!link_timer_period_raised)
        link_timer_period_raised = (timeBeginPeriod(1) == TIMERR_NOERROR);
}

void LinkRestoreTimerResolution()
{
    if (link_timer_period_raised) {
        timeEndPeriod(1);
        link_timer_period_raised = false;
    }
}

#else  // !defined(_WIN32)

#define ReleaseSemaphore(sem, nrel, orel) \
    do {                                  \
        for (int i = 0; i < nrel; i++)    \
            link_sem_post(sem);           \
    } while (0)
#define WAIT_TIMEOUT -1

uint32_t GetTickCount()
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint32_t)((uint64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000);
}

// The GB/RFU IPC paths use the named link semaphores as event-style wakeups.
void SetEvent(link_sem_t* s)
{
    link_sem_post(s);
}

void ResetEvent(link_sem_t* s)
{
    while (link_sem_trywait(s) == 0)
        ;
}

#ifdef HAVE_SEM_TIMEDWAIT

// Android hands out CLOCK_REALTIME steps at will (NTP, the telephony stack,
// the user), and a stepped wall clock makes a CLOCK_REALTIME sem_timedwait()
// either return instantly or hang far past its deadline -- which for the link
// means spurious comm errors or a wedged emulator. Bionic's monotonic variant
// avoids that; it has existed since API 28.
#if defined(__ANDROID__) && __ANDROID_API__ >= 28
#define VBAM_LINK_TIMEDWAIT_CLOCK CLOCK_MONOTONIC
#define vbam_link_sem_timedwait   sem_timedwait_monotonic_np
#else
#define VBAM_LINK_TIMEDWAIT_CLOCK CLOCK_REALTIME
#define vbam_link_sem_timedwait   sem_timedwait
#endif

int WaitForSingleObject(link_sem_t* s, int t)
{
    if (t <= 0)
        return link_sem_trywait(s) ? WAIT_TIMEOUT : 0;

    struct timespec ts;
    clock_gettime(VBAM_LINK_TIMEDWAIT_CLOCK, &ts);
    ts.tv_sec += t / 1000;
    ts.tv_nsec += (t % 1000) * 1000000;
    if (ts.tv_nsec >= 1000000000) {
        ts.tv_sec++;
        ts.tv_nsec -= 1000000000;
    }
    do {
        if (!vbam_link_sem_timedwait(s, &ts))
            return 0;
    } while (errno == EINTR);
    return WAIT_TIMEOUT;
}

#else
// macOS has no sem_timedwait(); emulate it with the same bounded
// sem_trywait + short-sleep poll LinkMemLock uses below. The previous
// emulation parked in sem_wait() with a SIGALRM/setitimer interrupt,
// which swapped a process-global signal handler and ITIMER_REAL on
// every call -- unsafe with threads (the signal can be delivered to a
// thread that is not in sem_wait(), leaving this one parked past its
// deadline) and hostile to any other itimer user in the process.
int WaitForSingleObject(link_sem_t* s, int t)
{
    if (link_sem_trywait(s) == 0)
        return 0;
    if (t <= 0)
        return WAIT_TIMEOUT;

    const uint32_t start = GetTickCount();
    do {
        struct timespec ts = { 0, 200000 }; // 0.2 ms, as in LinkMemLock
        nanosleep(&ts, NULL);
        if (link_sem_trywait(s) == 0)
            return 0;
    } while ((int)(GetTickCount() - start) < t);
    return WAIT_TIMEOUT;
}
#endif
#endif

#define UNSUPPORTED -1
#define MULTIPLAYER 0
#define NORMAL8 1
#define NORMAL32 2
#define UART 3
#define JOYBUS 4
#define GP 5

static constexpr uint64_t TICKS_PER_FRAME = TICKS_PER_SECOND / 60;
static constexpr uint64_t BITS_PER_SECOND = 115200;
static constexpr uint64_t BYTES_PER_SECOND = BITS_PER_SECOND / 8;

static constexpr uint8_t kRfuBroadcastPayloadWords = 6;

uint32_t lastjoybusupdate = 0;
uint32_t nextjoybusupdate = 0;
uint32_t lastcommand = 0;
bool booted = false;

#define RFU_INIT 0
#define RFU_COMM 1
#define RFU_SEND 2
#define RFU_RECV 3

// A normal mode transfer that the master started, on the IPC link.
struct NormalTransfer {
    int32_t gap; // the master's time since it started the one before
    uint32_t word;
    uint8_t mode; // link_normal::Mode()
};
static constexpr uint32_t kNormalTransfers = 4096;

typedef struct {
    uint16_t linkdata[5];
    uint16_t linkcmd[4];
    uint16_t numtransfers;
    int32_t lastlinktime;
    uint8_t numgbas; //# of GBAs (max vbaid value plus 1), used in Single computer
    uint8_t trgbas;
    uint8_t linkflags;

    uint8_t rfu_proto[5]; // 0=UDP-like, 1=TCP-like protocols to see whether the data important or not (may or may not be received successfully by the other side)
    uint16_t rfu_qid[5];
    int32_t rfu_q[5];
    uint32_t rfu_signal[5];
    uint8_t rfu_is_host[5]; //request to join
    //uint8_t rfu_joined[5]; //bool //currenlty joined
    uint16_t rfu_reqid[5]; //id to join
    uint16_t rfu_clientidx[5]; //only used by clients
    int32_t rfu_linktime[5];
    uint32_t rfu_broadcastdata[5][kRfuBroadcastPayloadWords + 1]; //for 0x16/0x1d/0x1e?
    uint32_t rfu_gdata[5]; //for 0x17/0x19?/0x1e?
    int32_t rfu_state[5]; //0=none, 1=waiting for ACK
    uint8_t rfu_listfront[5];
    uint8_t rfu_listback[5];
    rfu_datarec rfu_datalist[5][256];

    /*uint16_t rfu_qidlist[5][256];
	uint16_t rfu_qlist[5][256];
	uint32_t rfu_datalist[5][256][255];
	uint32_t rfu_timelist[5][256];*/

    // Committed RCNT of each slot, published on every CPU write so peers in
    // General-Purpose mode can read our driven pin levels. Zero (the
    // creator's memset / zero-fill default) means "not in GP mode, drives
    // nothing", which is exactly right for a slot that never wrote RCNT.
    // Appended last so all existing field offsets are unchanged; sizeof
    // still grows, so mismatched old/new builds refuse to share a session
    // (the segment size / LinkFileShm layout checks catch it).
    uint16_t gp_rcnt[5];

    // Each slot's emulated-CPU tick counter (16.78 MHz), published on every
    // LinkUpdate. This is what paces the IPC link at CPU rate: while the
    // link is hot (a transfer happened within the last few frames), an
    // instance whose clock runs more than a couple of frames ahead of a
    // live peer's briefly sleeps instead of emulating onward, so two GUI
    // processes advance in lockstep the way two real GBAs on one cable do.
    // Single-writer per slot, wrapping uint32 arithmetic. Appended last:
    // field offsets are unchanged, sizeof grows, so mismatched old/new
    // builds refuse to share a session (layout check above).
    uint32_t core_clock[4];

    // An adapter session's pacing (RfuIpcPace): the slots in the host's
    // room (bits), and each one's core_clock when the room took its
    // current members, from which their progress is measured. Written by
    // the host alone. Appended last, as above.
    uint32_t rfu_pace_base[4];
    uint8_t rfu_pace_mask;

    // The Four Player Adapter (GbAdapterTick), under the structural lock:
    // the packet it sends, that packet's number, the players it goes on
    // with (bits), those of them who have sent all of their reply to it, and
    // the replies. Appended last, as above.
    GbFourPlayerAdapter gb4_adapter;
    uint32_t gb4_packet;
    uint8_t gb4_present;
    uint8_t gb4_ready;
    GbFourPlayerReply gb4_replies[4];

    // The normal mode transfers of the master, who does not wait for the
    // others to take them: how many it has started, the last of them, and how
    // many it had started when it last started a multiplayer one. Written by
    // the master alone. Appended last, as above.
    uint32_t normal_count;
    uint32_t normal_before;
    NormalTransfer normal[kNormalTransfers];
} LINKDATA;

// A fresh IPC session's topology: the creator alone, in slot 0, nothing in
// flight.
void LinkTopologyInit(LINKDATA* d)
{
    d->linkflags = 1;
    d->numgbas = 1;
    d->numtransfers = 0;
    for (int i = 0; i < 5; i++)
        d->linkdata[i] = 0xffff;
    for (int i = 0; i < 4; i++) {
        d->core_clock[i] = 0;
        d->rfu_pace_base[i] = 0;
    }
    d->rfu_pace_mask = 0;
    d->gb4_adapter.Reset();
    d->gb4_packet = 0;
    d->gb4_present = d->gb4_ready = 0;
}

class RFUServer {
public:
    Link* L = nullptr;

private:
    VBAM_MAYBE_UNUSED int numbytes;
    sf::SocketSelector fdset;
    VBAM_MAYBE_UNUSED int counter;
    VBAM_MAYBE_UNUSED int done;
    // How many more frames this server has sent each slave than it has had
    // back from it (Send, Recv).
    int lead[5] = {};

public:
    LinkStream tcpsocket[5];
    sf::IpAddress udpaddr[5] = { sf::IpAddress{0}, sf::IpAddress{0}, sf::IpAddress{0}, sf::IpAddress{0}, sf::IpAddress{0} };
    RFUServer(void);
    void ResetPacing(void)
    {
        for (int& l : lead)
            l = 0;
    }
    sf::Packet& Serialize(sf::Packet& packet, int slave);
    void DeSerialize(sf::Packet& packet, int slave);
    void Send(void);
    void Recv(void);
};

class RFUClient {
public:
    Link* L = nullptr;

private:
    sf::SocketSelector fdset;
    int numbytes;

public:
    sf::IpAddress serveraddr{0};
    unsigned short serverport;
    bool transferring;
    // Server frames taken in that no exchange has been run against yet
    // (Recv).
    int unspent_frames = 0;
    RFUClient(void);
    void Send(void);
    void Recv(void);
    sf::Packet& Serialize(sf::Packet& packet);
    void DeSerialize(sf::Packet& packet);
    void CheckConn(void);
};

// RFU crap (except for numtransfers note...should probably check that out)
VBAM_MAYBE_UNUSED LINKDATA* linkmem = NULL;
LINKDATA rfu_data;
uint8_t rfu_cmd, rfu_qsend, rfu_qrecv_broadcast_data_len;
int rfu_state, rfu_polarity, rfu_counter, rfu_masterq;
// numtransfers seems to be used interchangeably with linkmem->numtransfers
// in rfu code; probably a bug?
int rfu_transfer_end;
// in local comm, setting this keeps slaves from trying to communicate even
// when master isn't
uint16_t numtransfers = 0;

// time until next broadcast
int rfu_last_broadcast_time;

uint32_t rfu_masterdata[255];
bool rfu_enabled = false;
bool rfu_initialized = false;
bool rfu_waiting = false;
uint8_t rfu_qsend2, rfu_cmd2, rfu_lastcmd, rfu_lastcmd2;
uint16_t rfu_id, rfu_idx;
int gbaid = 0;
int gbaidx = 0;
bool rfu_ishost, rfu_cansend;
int rfu_lasttime;
uint32_t rfu_buf;
uint16_t PrevVAL = 0;
uint32_t PrevCOM = 0, PrevDAT = 0;
uint8_t rfu_numclients = 0;
uint8_t rfu_curclient = 0;
uint32_t rfu_clientlist[5];

RFUServer rfu_server;
RFUClient rfu_client;

GbLinkFlags gb_flags;

// Function statics of old, one per link.
int idle_probe_div = 0;
sf::Clock check_clock;
sf::Clock timeout_message_clock;
char reconnect_last_message[128];
char socket_error_buf[256];

// The link of one of a button press server's other players
// (linkButtons.cpp), which leaves the button press session to player 1's
// link.
bool buttons_host = false;

// Called now and then while a wait for another player's game holds this one
// (SetLinkWaitHook()), which can last as long as that game is paused.
std::function<void()> wait_hook;

Link()
{
    ls.L = this;
    lc.L = this;
    rfu_server.L = this;
    rfu_client.L = this;
}

// Zeroed, as the globals were.
static void* operator new(size_t size)
{
    void* p = ::operator new(size);
    memset(p, 0, size);
    return p;
}
static void operator delete(void* p) { ::operator delete(p); }

struct LinkDriver {
    typedef ConnectionState (Link::*ConnectFunc)();
    typedef ConnectionState (Link::*ConnectUpdateFunc)(char* const message, size_t size);
    typedef void (Link::*StartFunc)(uint16_t siocnt);
    typedef void (Link::*UpdateFunc)(int ticks);
    typedef void (Link::*CloseFunc)();

    LinkMode mode;
    ConnectFunc connect;
    ConnectUpdateFunc connectUpdate;
    StartFunc start;
    UpdateFunc update;
    CloseFunc close;
    bool uses_socket;
};

const LinkDriver* linkDriver = NULL;
ConnectionState gba_connection_state = LINK_OK;

int linktime = 0;

GBASockClient* dol = NULL;
sf::IpAddress joybusHostAddr = sf::IpAddress::LocalHost;
uint16_t joybus_port = GBASockClient::kPort;
uint16_t joybus_clock_port = GBASockClient::kClockPort;

static const LinkDriver linkDrivers[7];

enum {
    JOY_CMD_RESET = 0xff,
    JOY_CMD_STATUS = 0x00,
    JOY_CMD_READ = 0x14,
    JOY_CMD_WRITE = 0x15
};

typedef struct {
    LinkStream tcpsocket;
    sf::TcpListener tcplistener;
    uint16_t numslaves;
    int connectedSlaves;
    bool server;
    // speedhack toggle from EnableSpeedHacks(); currently write-only, kept
    // because it is part of the public link configuration surface.
    bool speed;
} LANLINKDATA;

class CableServer {
public:
    Link* L = nullptr;

private:
    sf::SocketSelector fdset;
    //timeval udptimeout;
    char inbuffer[256], outbuffer[256];
    int32_t* intinbuffer;
    uint16_t* uint16_tinbuffer;
    int32_t* intoutbuffer;
    uint16_t* uint16_toutbuffer;
    VBAM_MAYBE_UNUSED int done;

public:
    LinkStream tcpsocket[4];
    sf::IpAddress udpaddr[4] = { sf::IpAddress{0}, sf::IpAddress{0}, sf::IpAddress{0}, sf::IpAddress{0} };
    // The slaves whose frame for the transfer under way is in (Recv): a
    // transfer whose frames come in over several calls takes each once.
    bool got[4] = {};
    CableServer(void);
    void Send(void);
    bool Recv(void);
};

class CableClient {
public:
    Link* L = nullptr;

private:
    sf::SocketSelector fdset;
    char inbuffer[256], outbuffer[256];
    int32_t* intinbuffer;
    uint16_t* uint16_tinbuffer;
    int32_t* intoutbuffer;
    uint16_t* uint16_toutbuffer;
    VBAM_MAYBE_UNUSED int numbytes;

public:
    sf::IpAddress serveraddr{0};
    unsigned short serverport;
    bool transferring;
    CableClient(void);
    void Send(void);
    bool Recv(void);
    // budget_ms bounds the frame receive once the selector says something
    // is pending. The per-frame idle probe in CheckLinkConnection passes a
    // small budget: Windows' select() can report an idle connected socket
    // ready with nothing pending, and a full 50 ms budget there burned ~50
    // ms per emulated frame (the client crawled at ~17 fps in socket mode
    // while the server ran free). Frame completion itself is not the
    // probe's job -- the tick-throttled poll and the transfer paths use
    // the full budget.
    void CheckConn(int budget_ms = 50);
    // Takes the master's normal mode transfer that is in inbuffer.
    void TakeNormal();
    // Wait up to timeout_ms for data from the master -- the socket-mode
    // doorbell (see the ahead-throttle hold in UpdateCableSocket).
    bool WaitData(int timeout_ms);
};

// Wall-clock budget for peer waits (IPC semaphore waits, socket recv retry
// accumulation). Not user-configurable: the old 1 ms default dropped a
// healthy peer on nearly every in-game transfer, and nothing the user could
// set did better than 500. Tests set their own with SetLinkTimeout.
int linktimeout = 500;
LANLINKDATA lanlink;
uint16_t cable_data[4];
bool cable_absent = false; // from the transfer under way: InMultiplayerMode()

// Normal mode on the cable (internal/linkNormal.h): the transfer that a slave takes.
bool normal_pending = false; // told of it over the socket, and not at it yet
bool normal_busy = false;    // it is under way
uint32_t normal_word = 0;
uint8_t normal_mode = 0;
// The words before it, the last first.
uint32_t normal_passed[2] = {};
// IPC: how many of the master's this side has taken.
uint32_t normal_taken = 0;
// Add extra byte to suppress warning.
CableServer ls;
CableClient lc;

bool IsValidClientTopology(uint16_t playerId, uint16_t numSlaves)
{
    // The server is player 0 and the fixed-size link arrays hold at most
    // three clients.  A client must therefore receive an ID in [1, 3]
    // which is also present in the announced topology.
    return numSlaves >= 1 && numSlaves <= 3 &&
           playerId >= 1 && playerId <= numSlaves;
}

// time to end of single GBA's transfer, in 16.78 MHz clock ticks
// first index is GBA #
VBAM_MAYBE_UNUSED static constexpr int trtimedata[4][4] = {
    // 9600 38400 57600 115200
    { 34080, 8520, 5680, 2840 },
    { 65536, 16384, 10923, 5461 },
    { 99609, 24903, 16602, 8301 },
    { 133692, 33423, 22282, 11141 }
};

// time to end of transfer
// for 3 slaves, this is time to transfer machine 4
// for < 3 slaves, this is time to transfer last machine + time to detect lack
// of start bit from next slave
// first index is (# of slaves) - 1
static constexpr int trtimeend[3][4] = {
    // 9600 38400 57600 115200
    { 72527, 18132, 12088, 6044 },
    { 106608, 26652, 17768, 8884 },
    { 133692, 33423, 22282, 11141 }
};

// The slave paces each transfer start to the master's published clock so
// exchanges land at hardware-plausible emulated times. If the slave's clock
// is further behind than this, the clocks are desynced (an instance was
// paused or backgrounded, or the idle-overflow clamp fired on one side
// only); waiting out the difference just serves dead air while the peer
// waits for our reply, so resync and start immediately instead.
static constexpr int kMaxLinkClockLagTicks = 10 * (TICKS_PER_SECOND / 60);

// Loose lockstep in the other direction: real linked GBAs share one wall
// clock, but two emulator processes don't, and the master pays all the
// blocking costs of the link (semaphore waits, socket receives), so the
// slave's emulated clock tends to run AHEAD of the master's transfer
// stream. A slave that gets several frames ahead piles up vblanks without
// serial IRQs and the game declares the link dead (Pokémon errors after 10
// quiet vblanks, mid-trade). Once the slave is more than this far ahead of
// the last transfer, it briefly sleeps instead of emulating onward --
// bounded by a per-gap wall budget so a master that legitimately stopped
// transferring (scene fade, menu, or gone entirely) can only slow the
// slave down for a moment, never freeze it.
static constexpr int kMaxLinkClockAheadTicks = 3 * (TICKS_PER_SECOND / 60);

// How far past its time a slave can come to a normal mode transfer and take the
// next one from that time, not later: some steps of the CPU between two updates
// of the link.
static constexpr int kNormalCarryTicks = 1024;

// CPU-rate lockstep for the IPC link (see LINKDATA::core_clock): while the
// link is hot -- own clock within kHotWindowTicks of the last transfer --
// an instance more than kMaxLinkLeadTicks of emulated time ahead of a live
// peer sleeps briefly instead of emulating onward. Outside the hot window
// (single-player sections, a peer that has not loaded a ROM yet) both
// instances free-run.
static constexpr int32_t kMaxLinkLeadTicks = 2 * (TICKS_PER_SECOND / 60);
static constexpr int32_t kHotWindowTicks = 8 * (TICKS_PER_SECOND / 60);
uint32_t last_hot_own_clock = 0;
bool hot_ever_transferred = false;
// Leads are measured relative to the moment the link became hot, NOT from
// process start: instances legitimately diverge by minutes of emulated
// time while the link is cold (one player boots or fast-forwards long
// before the other reaches the Cable Club), and that pre-existing offset
// is the game's business to synchronize, not ours. Pacing only equalizes
// the RATE of progress while transfers are flowing.
bool link_was_hot = false;
uint32_t hot_base_own = 0;
uint32_t hot_base_peer[4] = { 0, 0, 0, 0 };
// Generous: the throttle must ride out multi-second peer stalls (occluded
// window, coalesced timers), not just
// scheduler jitter. It only engages while this side is already several
// frames ahead of the transfer stream, and it disengages the moment the
// master publishes the next transfer, so a master that legitimately
// paused transfers costs at most one budget's worth of slowdown before
// the slave runs free again.
static constexpr int kAheadThrottleBudgetUs = 10000000;
int ahead_throttle_budget_us = kAheadThrottleBudgetUs;

// How often an in-flight IPC wait re-verifies that a stalled peer's
// process still exists (see LinkPeerAlive further down). A GUI emulator
// process can stop emulating INDEFINITELY for reasons that have nothing to
// do with the game -- an occluded window, timer coalescing, a dragged
// window, GPU contention, an Android app in the background -- and a real
// cable never times out, so there is deliberately NO wall-clock ceiling on
// the wait itself. linktimeout is the probe granularity of the wait, not a
// drop deadline; a peer that left cleanly cleared its flag and is dropped
// immediately, one whose process died with the flag still set is caught by
// the periodic liveness probe.
static constexpr int kPeerAliveProbeMs = 2000;

// Wait for a linksync token during an in-flight IPC transfer. Returns
// false when the wait should be abandoned (peer left the session, local
// close requested, or the peer's process died). peer_mask selects
// the linkflags bits that must stay set for the wait to keep going.

// ---------------------------------------------------------------------------
// Cable-path tracing: set VBAM_TRACE_CABLE=1 to stream per-transfer events
// (starts, latches, commits, timeouts, drops) to stderr with linktime /
// numtransfers stamps. Always compiled — unlike the VBAM_TRACE_SIO hooks in
// gba.cpp, which only exist under the VBAM_HB_TRACE build flag — because a
// game like Pokémon clocks nine transfers per frame and per-transfer
// visibility is the only way to diagnose a stall in a release build. Cost
// when disabled is one cached-bool test per event.
// Trace sink: stderr when VBAM_TRACE_CABLE is set in the environment; a
// per-process /tmp/vbam-cable-<pid>.log when the trigger file
// /tmp/vbam-trace-cable exists (`touch /tmp/vbam-trace-cable`) -- that
// second path is for GUI instances launched from Finder, whose stderr goes
// nowhere. NULL means tracing is off.
FILE* CableTraceStream()
{
    static FILE* const stream = []() -> FILE* {
        const char* v = getenv("VBAM_TRACE_CABLE");
        if (v && *v && *v != '0')
            return stderr;
#ifndef _WIN32
        if (FILE* trigger = fopen("/tmp/vbam-trace-cable", "r")) {
            fclose(trigger);
            char path[64];
            snprintf(path, sizeof(path), "/tmp/vbam-cable-%d.log",
                (int)getpid());
            FILE* f = fopen(path, "w");
            if (f)
                setvbuf(f, NULL, _IOLBF, 0);
            return f;
        }
#endif
        return NULL;
    }();
    return stream;
}

#if defined(__GNUC__)
__attribute__((format(printf, 2, 3)))
#endif
void CableTrace(const char* fmt, ...)
{
    FILE* out = CableTraceStream();
    if (!out)
        return;
    char buf[256];
    va_list args;
    va_start(args, fmt);
    vsnprintf(buf, sizeof(buf), fmt, args);
    va_end(args);
    const uint32_t ms = GetTickCount();
    fprintf(out, "[CABLE %u.%03u] %s\n", ms / 1000, ms % 1000, buf);
}

// RFU-path tracing: set VBAM_TRACE_RFU=1 (or `touch /tmp/vbam-trace-rfu`
// for Finder-launched GUI instances) to stream every wireless-adapter
// transfer to stderr / a per-pid log: the word the game clocked out, the
// state machine's reply, and the state/command context. The adapter
// protocol is a strict request/response lockstep, so this is the only
// diagnostic that shows *which* exchange desynchronized a game's RFU
// library. Same design as CableTraceStream above.
FILE* RfuTraceStream()
{
    static FILE* const stream = []() -> FILE* {
        const char* v = getenv("VBAM_TRACE_RFU");
        if (v && *v && *v != '0')
            return stderr;
#ifndef _WIN32
        if (FILE* trigger = fopen("/tmp/vbam-trace-rfu", "r")) {
            fclose(trigger);
            char path[64];
            snprintf(path, sizeof(path), "/tmp/vbam-rfu-%d.log",
                (int)getpid());
            FILE* f = fopen(path, "w");
            if (f)
                setvbuf(f, NULL, _IOLBF, 0);
            return f;
        }
#endif
        return NULL;
    }();
    return stream;
}

#if defined(__GNUC__)
__attribute__((format(printf, 2, 3)))
#endif
void RfuTrace(const char* fmt, ...)
{
    FILE* out = RfuTraceStream();
    if (!out)
        return;
    char buf[256];
    va_list args;
    va_start(args, fmt);
    vsnprintf(buf, sizeof(buf), fmt, args);
    va_end(args);
    // The player, as two instances on one terminal share stderr.
    const uint32_t ms = GetTickCount();
    fprintf(out, "[RFU %u.%03u P%d] %s\n", ms / 1000, ms % 1000,
        GetLinkPlayerId(), buf);
}

// Hodgepodge
uint8_t tspeed = 3;
int transfer_direction = 0;
uint16_t linkid = 0;
#if (defined __WIN32__ || defined _WIN32)
HANDLE linksync[4];
#else
VBAM_MAYBE_UNUSED link_sem_t* linksync[4];
#endif
int transfer_start_time_from_master = 0;
// The socket slave's lead on the master's transfer stream, kept from one
// transfer to the next (see UpdateCableSocket); linktime counts from the
// last transfer.
int sock_slave_lead = 0;
#if (defined __WIN32__ || defined _WIN32)
HANDLE mmf = NULL;
#else
VBAM_MAYBE_UNUSED int mmf = -1;
#endif
// Interprocess lock guarding *structural* mutations of the shared linkmem
// metadata: slot allocation in InitIPC, the linkflags/numgbas connection
// topology, numtransfers/trgbas bookkeeping, and disconnect cleanup. It is
// deliberately NOT held across the per-transfer handshake waits on
// linksync[] -- those semaphores coordinate who-sends-when between master
// and slaves, and holding this lock across them would deadlock (the master
// would wait for a slave that can't proceed without the same lock). Keep
// every guarded region short and free of blocking waits.
#if (defined __WIN32__ || defined _WIN32)
HANDLE linkmem_lock = NULL;
#else
link_sem_t* linkmem_lock = LINK_SEM_FAILED;
#endif

// ---------------------------------------------------------------------------
// Names of the shared IPC objects.
//
// VBAM_LINK_NAMESPACE (sanitized to [A-Za-z0-9_-], at most 10 chars) lets a
// test harness or CI job run link sessions isolated from a real emulator on
// the same machine. With it unset, every name is byte-identical to the
// historical ones. Longest macOS-visible name is "/VBA link event <sfx>N" =
// 17 + 10 chars, under the 31-char macOS shm/sem name limit.
// SetLinkNamespace's, when set: a button press server's IPC link with its
// player 2 keeps to a namespace of its own (linkButtons.cpp).
std::string link_namespace_set;
bool link_namespace_is_set = false;

void SetLinkNamespace(const char* name)
{
    link_namespace_is_set = name != nullptr;
    link_namespace_set.clear();
    for (const char* p = name; p && *p && link_namespace_set.size() < 10; p++)
        if (isalnum((unsigned char)*p) || *p == '_' || *p == '-')
            link_namespace_set += *p;
}

const char* GetLinkNamespace()
{
    return LinkNamespaceSuffix().c_str();
}

const std::string& LinkNamespaceSuffix()
{
    if (link_namespace_is_set)
        return link_namespace_set;
    static const std::string suffix = [] {
        std::string s;
        if (const char* env = getenv("VBAM_LINK_NAMESPACE")) {
            for (const char* p = env; *p && s.size() < 10; p++)
                if (isalnum((unsigned char)*p) || *p == '_' || *p == '-')
                    s += *p;
        }
        return s;
    }();
    return suffix;
}

#if !(defined __WIN32__ || defined _WIN32) && !defined(VBAM_LINK_NO_IPC)
// Open the lock file at path and take an exclusive flock(2) on it, blocking
// until it is ours; returns the descriptor, or -1 if the file cannot be
// opened or locked.
//
// The last instance out of a session deletes the lock files while it holds
// this lock, so the session leaves nothing behind. A waiter blocked on the
// same file then wakes holding a lock on a file that is no longer at that
// path, while a newcomer may already have created and locked a fresh one
// there. So once the lock is taken, check that the path still names the
// locked file, and start over on the new one when it does not. Builds older
// than this never deleted these files and do not check; only an old and a
// new build starting in the same namespace, within the moment a session
// ends, could both get the lock.
static int LinkLockFileAcquire(const std::string& path, mode_t mode)
{
    for (;;) {
        int fd = open(path.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, mode);
        if (fd < 0)
            return -1;
        fchmod(fd, mode); // umask-proof; any user may take the lock
        int r;
        do {
            r = flock(fd, LOCK_EX);
        } while (r != 0 && errno == EINTR);
        if (r != 0) {
            close(fd);
            return -1;
        }
        struct stat held, named;
        if (fstat(fd, &held) == 0 && stat(path.c_str(), &named) == 0
            && held.st_dev == named.st_dev && held.st_ino == named.st_ino)
            return fd;
        close(fd); // deleted by the last one out of a session; retry
    }
}
#endif

#if (defined __WIN32__ || defined _WIN32)
#define LINK_NAME_PREFIX ""
#else
#define LINK_NAME_PREFIX "/"
#endif

// The named-object backends (Windows, and POSIX outside VBAM_LINK_FILE_SHM).
// The file-backed one keeps everything in one mapping and names nothing.
#if !defined(VBAM_LINK_FILE_SHM)
std::string LinkShmName()
{
    return LINK_NAME_PREFIX LOCAL_LINK_NAME + LinkNamespaceSuffix();
}

std::string LinkSemName(int i)
{
    return LINK_NAME_PREFIX "VBA link event " + LinkNamespaceSuffix() + (char)('1' + i);
}

std::string LinkDoorbellName(int i)
{
    return LINK_NAME_PREFIX "VBA link doorbell " + LinkNamespaceSuffix() + (char)('1' + i);
}

std::string LinkLockSemName()
{
    return LINK_NAME_PREFIX "VBA link lock" + LinkNamespaceSuffix();
}
#endif  // !defined(VBAM_LINK_FILE_SHM)

#if !(defined __WIN32__ || defined _WIN32) && !defined(VBAM_LINK_FILE_SHM) && !defined(VBAM_LINK_NO_IPC)
// The POSIX backend pairs the named objects above with two flock(2)-based
// lock files, which the last instance out deletes along with the per-slot
// liveness files, under ".init" (see LinkLockFileAcquire for why that is
// safe):
//  - ".init" is held exclusively for the whole of InitIPC's role selection
//    and CloseIPC's last-one-out probe, so a joiner can never observe a
//    half-initialized segment or race the creator for slot 0.
//  - ".flock" is held shared by every attached instance for its whole
//    session. flock locks die with their process (even on SIGKILL), so a
//    LOCK_EX|LOCK_NB probe succeeding proves any existing shm/semaphores
//    are a crashed run's leftovers: sweep them and recreate instead of
//    joining a corpse (macOS shm objects otherwise persist until reboot).
//    The Android backend below already works this way.
// They live in a world-writable directory because the POSIX shm/sem
// namespace is system-global: a per-user $TMPDIR would let two users'
// probes disagree about one global object.
int link_liveness_fd = -1;

std::string LinkLockFilePath(const char* which)
{
    std::string dir = LOCAL_LINK_DIR;
    if (dir.empty())
        if (const char* env = getenv("VBAM_LINK_DIR"))
            dir = env;
    if (dir.empty())
        dir = "/tmp";
    return dir + "/vbam-link" + LinkNamespaceSuffix() + which;
}

// RAII holder of the exclusive ".init" lock.
class LinkInitLock {
public:
    explicit LinkInitLock(const std::string& path)
        : path_(path)
    {
        fd_ = LinkLockFileAcquire(path_, 0666);
    }
    ~LinkInitLock()
    {
        if (fd_ >= 0) {
            flock(fd_, LOCK_UN);
            close(fd_);
        }
    }
    bool held() const { return fd_ >= 0; }
    // Delete the lock file itself, keeping the lock until destruction: a
    // waiter then finds the path gone or replaced and starts over.
    void Unlink()
    {
        if (fd_ >= 0)
            unlink(path_.c_str());
    }
    LinkInitLock(const LinkInitLock&) = delete;
    LinkInitLock& operator=(const LinkInitLock&) = delete;

private:
    std::string path_;
    int fd_ = -1;
};
#endif  // POSIX named-object backend

#if (defined __WIN32__ || defined _WIN32)
// Windows has no lock files to fence InitIPC with, but a named mutex does
// the same: held for the whole of InitIPC's role selection and object
// creation, and for CloseIPC's teardown, so a joiner never sees a session
// whose creator has not yet claimed slot 0 or created the handshake
// semaphores, nor one whose last member is halfway through closing it (its
// objects vanish with their last handle). A holder that dies leaves it
// abandoned, which the next waiter still acquires.
std::string LinkInitLockName()
{
    return "VBA link init " + LinkNamespaceSuffix();
}

// RAII holder of the init mutex.
class LinkInitLock {
public:
    explicit LinkInitLock(const std::string& name)
    {
        mutex_ = CreateMutexA(NULL, FALSE, name.c_str());
        if (mutex_ != NULL) {
            const DWORD r = WaitForSingleObject(mutex_, INFINITE);
            held_ = (r == WAIT_OBJECT_0 || r == WAIT_ABANDONED);
        }
    }
    ~LinkInitLock()
    {
        if (mutex_ != NULL) {
            if (held_)
                ReleaseMutex(mutex_);
            CloseHandle(mutex_);
        }
    }
    bool held() const { return held_; }
    LinkInitLock(const LinkInitLock&) = delete;
    LinkInitLock& operator=(const LinkInitLock&) = delete;

private:
    HANDLE mutex_ = NULL;
    bool held_ = false;
};
#endif  // Windows

#if defined(VBAM_LINK_FILE_SHM)
// ---------------------------------------------------------------------------
// File-backed IPC backend (Android, macOS)
//
// Bionic offers none of the named POSIX IPC this code was written against:
// shm_open()/shm_unlink() do not exist, and sem_open()/sem_close()/
// sem_unlink() are stubs that always fail with ENOSYS. memfd_create() is
// API 30+ and, being anonymous, cannot be found by a peer by name anyway.
// macOS has them, but an App Sandboxed process is only allowed to use
// names prefixed by an application-group identifier (see the
// VBAM_LINK_FILE_SHM note at the top of the file).
//
// So the entire session lives in one MAP_SHARED mapping of a regular file
// in a directory every instance resolves identically -- the app's private
// cache dir on Android, the sandbox container's $TMPDIR or /tmp on macOS --
// with the structural lock and the four handshake semaphores placed
// *inside* that mapping. On Android they are process-shared unnamed
// semaphores (sem_init(..., pshared=1, ...) futexes on the shared address);
// on macOS they are the atomic-counter link_sem_t above. Either way every
// existing wait/post call site keeps working untouched.
//
// Each participant also holds a shared flock() on the file for as long as it
// is connected. That answers the two questions the named-IPC version got
// from O_EXCL: "am I the first instance?" is "can I take the lock
// exclusively?", and "am I the last one out?" is the same probe at teardown.
// Unlike a leftover shm object, it also makes a segment abandoned by a
// crashed instance detectable -- nobody holds the lock, so the next instance
// reinitializes it instead of joining a dead session with every slot marked
// taken. Role selection is serialized through a separate lock file so two
// instances starting at once cannot both decide they are the creator.
// ---------------------------------------------------------------------------

#define VBAM_LINK_SHM_MAGIC 0x4c4b4256u  // 'VBKL'

struct LinkFileShm {
    uint32_t magic;    // written last by the creator; joiners wait to see it
    uint32_t layout;   // sizeof(LINKDATA), so a stale file of a different
                       // build is rejected rather than misread
    link_sem_t lock;        // the linkmem structural lock, initial count 1
    link_sem_t sync[4];     // the per-slot handshake semaphores, initial count 0
    link_sem_t doorbell[4]; // transfer-start doorbells (macOS only, see below)
    LINKDATA data;     // what linkmem points at
};

LinkFileShm* link_file_shm = NULL;
int link_file_shm_fd = -1;
// Android: the app's private dir is already ours alone. macOS: /tmp is
// shared by every user on the machine, and the named-object backend let
// any user's instance join (0777 objects, 0666 lock files), so keep that.
#if defined(__APPLE__)
static constexpr mode_t kLinkFileShmMode = 0666;
#else
static constexpr mode_t kLinkFileShmMode = 0600;
#endif
bool link_file_shm_created = false;
std::string link_file_shm_path;

#if !defined(__APPLE__)
// The app's own cache dir, derived without any framework calls: for an
// Android app process /proc/self/cmdline is the package name (possibly with
// a ":subprocess" suffix), and the Android user id is the uid divided by the
// per-user offset. Returns an empty string when we are plainly not running
// as an app (an adb-shell binary, a test runner), whose cmdline is a path.
std::string AndroidAppCacheDir()
{
    int fd = open("/proc/self/cmdline", O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return std::string();

    char cmdline[192];
    ssize_t n = read(fd, cmdline, sizeof(cmdline) - 1);
    close(fd);
    if (n <= 0)
        return std::string();
    cmdline[n] = '\0';

    char* colon = strchr(cmdline, ':');
    if (colon != NULL)
        *colon = '\0';
    // A package name, not a path to an executable.
    if (cmdline[0] == '\0' || cmdline[0] == '/' || strchr(cmdline, '.') == NULL)
        return std::string();

    char path[PATH_MAX];
    snprintf(path, sizeof(path), "/data/user/%d/%s/cache",
        (int)(getuid() / 100000), cmdline);
    return std::string(path);
}
#endif  // !defined(__APPLE__)

bool LinkDirUsable(const std::string& dir)
{
    if (dir.empty())
        return false;
    struct stat st;
    if (stat(dir.c_str(), &st) != 0 || !S_ISDIR(st.st_mode))
        return false;
    return access(dir.c_str(), R_OK | W_OK | X_OK) == 0;
}

// Locate the backing file, preferring anything the frontend or the user
// pointed us at. All instances must resolve this to the same path, which is
// why the candidates are process-independent.
const std::string& LinkFileShmPath()
{
    if (!link_file_shm_path.empty())
        return link_file_shm_path;

    const char* env_dir = getenv("VBAM_LINK_DIR");
    const char* tmp_dir = getenv("TMPDIR");
#if defined(__APPLE__)
    // Under the App Sandbox the process cannot touch /tmp, but $TMPDIR is
    // the container's own temp dir, shared by every instance of this bundle
    // (containers are per bundle id, not per process) -- exactly the peers
    // we can link with. Outside the sandbox keep /tmp, the system-global,
    // world-writable place the old lock files lived in, so instances run
    // by different users (or with different $TMPDIRs) still find each
    // other; a per-user $TMPDIR is only the fallback.
    const bool sandboxed = getenv("APP_SANDBOX_CONTAINER_ID") != NULL;
    const std::string candidates[] = {
        LOCAL_LINK_DIR,
        env_dir != NULL ? std::string(env_dir) : std::string(),
        sandboxed && tmp_dir != NULL ? std::string(tmp_dir) : std::string(),
        std::string("/tmp"),
        tmp_dir != NULL ? std::string(tmp_dir) : std::string(),
    };
#else
    const char* run_dir = getenv("XDG_RUNTIME_DIR");
    const std::string candidates[] = {
        LOCAL_LINK_DIR,
        env_dir != NULL ? std::string(env_dir) : std::string(),
        tmp_dir != NULL ? std::string(tmp_dir) : std::string(),
        run_dir != NULL ? std::string(run_dir) : std::string(),
        AndroidAppCacheDir(),
        std::string("/data/local/tmp"),
    };
#endif

    for (const std::string& dir : candidates) {
        if (LinkDirUsable(dir)) {
            // Same VBAM_LINK_NAMESPACE isolation as the named objects, so
            // concurrent test runs (and deliberately separate sessions)
            // never share a segment.
            link_file_shm_path = dir + "/vbam-link" + LinkNamespaceSuffix() + ".shm";
            break;
        }
    }
    return link_file_shm_path;
}

void LinkFileShmUnlinkFiles()
{
    if (link_file_shm_path.empty())
        return;
    unlink(link_file_shm_path.c_str());
    // The ".lock" init fence is left to its holder (LinkFileShmClose),
    // since only an instance holding it may delete it (see
    // LinkLockFileAcquire).
    // The per-slot liveness files (see LinkAliveFilePath). Only ever
    // reached when nobody holds the session's shared lock, so no live
    // instance can still be flock-holding one of these.
    for (int i = 0; i < 4; i++)
        unlink((link_file_shm_path + ".slot" + (char)('0' + i)).c_str());
}

// Release our mapping and liveness lock; the last instance out also removes
// the backing file so a later run starts from a clean slate.
void LinkFileShmClose()
{
    if (link_file_shm != NULL) {
        void* base = link_file_shm;
        link_file_shm = NULL;
        munmap(base, sizeof(LinkFileShm));
    }
    if (link_file_shm_fd >= 0) {
        // Under the same init fence LinkFileShmOpen() takes, so a joiner
        // that has already opened the file but not yet probed it cannot
        // have the path unlinked from under it (it would otherwise become
        // the creator of an orphaned inode nobody else can find).
        const std::string lock_path = link_file_shm_path + ".lock";
        int init_fd = LinkLockFileAcquire(lock_path, kLinkFileShmMode);
        // Taking the lock exclusively can only succeed if no other instance
        // still holds its shared lock, i.e. we really are the last one out.
        if (flock(link_file_shm_fd, LOCK_EX | LOCK_NB) == 0) {
            LinkFileShmUnlinkFiles();
            if (init_fd >= 0)
                unlink(lock_path.c_str());
        }
        close(link_file_shm_fd);  // also drops the flock
        link_file_shm_fd = -1;
        if (init_fd >= 0) {
            flock(init_fd, LOCK_UN);
            close(init_fd);
        }
    }
    link_file_shm_created = false;
}

// Map the shared session, creating and initializing it if we are first.
// On success link_file_shm is mapped and link_file_shm_created says which role
// we took; on failure nothing is left open.
bool LinkFileShmOpen()
{
    const std::string& path = LinkFileShmPath();
    if (path.empty()) {
        fprintf(stderr,
            "gbaLink: no writable directory for the IPC link segment; set "
            "VBAM_LINK_DIR or use the LAN link instead\n");
        return false;
    }

    // Serialize creator/joiner selection across instances. Best effort: if
    // the lock file cannot be opened we still work, just with the same
    // startup race the named-IPC backends have.
    const std::string lock_path = path + ".lock";
    int init_fd = LinkLockFileAcquire(lock_path, kLinkFileShmMode);

    link_file_shm_fd = open(path.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, kLinkFileShmMode);
    if (link_file_shm_fd < 0) {
        fprintf(stderr, "gbaLink: cannot open %s: %s\n", path.c_str(), strerror(errno));
        if (init_fd >= 0) {
            flock(init_fd, LOCK_UN);
            close(init_fd);
        }
        return false;
    }

    // Nobody holding a shared lock means no live peer: we are the first
    // instance, and anything already in the file is a crashed run's corpse.
    link_file_shm_created = flock(link_file_shm_fd, LOCK_EX | LOCK_NB) == 0;

    void* map = MAP_FAILED;
    if (link_file_shm_created) {
        if (ftruncate(link_file_shm_fd, 0) == 0
            && ftruncate(link_file_shm_fd, (off_t)sizeof(LinkFileShm)) == 0) {
            map = mmap(NULL, sizeof(LinkFileShm), PROT_READ | PROT_WRITE,
                MAP_SHARED, link_file_shm_fd, 0);
        }
        if (map != MAP_FAILED) {
            LinkFileShm* shm = (LinkFileShm*)map;
            memset(shm, 0, sizeof(*shm));
            fchmod(link_file_shm_fd, kLinkFileShmMode); // umask-proof
#if defined(__APPLE__)
            link_sem_init(&shm->lock, 1);
            for (int i = 0; i < 4; i++) {
                link_sem_init(&shm->sync[i], 0);
                link_sem_init(&shm->doorbell[i], 0);
            }
            const bool ok = true;
#else
            bool ok = sem_init(&shm->lock, 1, 1) == 0;
            for (int i = 0; i < 4 && ok; i++)
                ok = sem_init(&shm->sync[i], 1, 0) == 0;
#endif
            if (!ok) {
                fprintf(stderr, "gbaLink: sem_init failed: %s\n", strerror(errno));
                munmap(map, sizeof(LinkFileShm));
                map = MAP_FAILED;
            } else {
                // Claim slot 0 before publishing. The init lock is released
                // below, before InitIPC() goes on, so a joiner can reach the
                // slot search while the creator is still in InitIPC(); an
                // empty topology would hand it slot 0 as well.
                LinkTopologyInit(&shm->data);
                shm->layout = (uint32_t)sizeof(LINKDATA);
                // Publish last: a joiner spins on magic, and this release
                // store is what makes the initialized semaphores visible.
                __atomic_store_n(&shm->magic, VBAM_LINK_SHM_MAGIC, __ATOMIC_RELEASE);
            }
        }
    } else {
        // A peer is alive, so the segment is fully initialized -- the init
        // lock above held us behind the creator until it published magic.
        struct stat st;
        if (fstat(link_file_shm_fd, &st) == 0
            && (size_t)st.st_size >= sizeof(LinkFileShm)) {
            map = mmap(NULL, sizeof(LinkFileShm), PROT_READ | PROT_WRITE,
                MAP_SHARED, link_file_shm_fd, 0);
        }
        if (map != MAP_FAILED) {
            LinkFileShm* shm = (LinkFileShm*)map;
            if (__atomic_load_n(&shm->magic, __ATOMIC_ACQUIRE) != VBAM_LINK_SHM_MAGIC
                || shm->layout != (uint32_t)sizeof(LINKDATA)) {
                fprintf(stderr, "gbaLink: %s is not a usable link segment\n", path.c_str());
                munmap(map, sizeof(LinkFileShm));
                map = MAP_FAILED;
            }
        }
    }

    if (map == MAP_FAILED) {
        if (link_file_shm_created) {
            LinkFileShmUnlinkFiles();
            if (init_fd >= 0)
                unlink(lock_path.c_str());
        }
        close(link_file_shm_fd);
        link_file_shm_fd = -1;
        link_file_shm_created = false;
        if (init_fd >= 0) {
            flock(init_fd, LOCK_UN);
            close(init_fd);
        }
        return false;
    }

    // Downgrade to (or take) the shared lock we hold while connected. Safe
    // to do under the init lock: no other instance can be probing for the
    // exclusive lock right now.
    flock(link_file_shm_fd, LOCK_SH);
    if (init_fd >= 0) {
        flock(init_fd, LOCK_UN);
        close(init_fd);
    }

    link_file_shm = (LinkFileShm*)map;
    return true;
}
#endif  // defined(VBAM_LINK_FILE_SHM)

// ---------------------------------------------------------------------------
// Per-slot liveness for the IPC link.
//
// A stalled peer must never be dropped on a timer: a real cable never times
// out, and a GUI emulator process can legitimately stop emulating for a
// very long time (occluded or dragged window, modal dialog, an Android app
// sent to the background). But a peer whose PROCESS died with its linkflags
// bit still set would otherwise hang every wait forever, so each instance
// holds a per-slot token that its OS releases on any exit, even SIGKILL: a
// named kernel object on Windows (it vanishes when the owning process's
// last handle closes), an flock(2)-held file everywhere else (the lock dies
// with the process). LinkPeerAlive() probes that token to tell "slow" from
// "gone" without ever putting a deadline on "slow".
#if (defined __WIN32__ || defined _WIN32)
HANDLE link_alive_handle = NULL;

std::string LinkAliveName(int slot)
{
    return "VBA link alive " + LinkNamespaceSuffix() + (char)('1' + slot);
}

void LinkAliveAcquire(int slot)
{
    if (link_alive_handle == NULL)
        link_alive_handle = CreateEventA(NULL, TRUE, FALSE, LinkAliveName(slot).c_str());
}

void LinkAliveRelease()
{
    if (link_alive_handle != NULL) {
        CloseHandle(link_alive_handle);
        link_alive_handle = NULL;
    }
}

bool LinkPeerAlive(int slot)
{
    // The named object exists exactly while some process holds a handle to
    // it; close the probe handle immediately so we never keep a dead
    // peer's token alive ourselves between probes.
    HANDLE h = OpenEventA(SYNCHRONIZE, FALSE, LinkAliveName(slot).c_str());
    if (h != NULL) {
        CloseHandle(h);
        return true;
    }
    return false;
}

#elif defined(VBAM_LINK_NO_IPC)

// No IPC session can exist, so there is never a peer to probe.
void LinkAliveAcquire(int)
{
}

void LinkAliveRelease()
{
}

VBAM_MAYBE_UNUSED bool LinkPeerAlive(int)
{
    return true;
}

#else  // POSIX (including Android)

int link_alive_fd = -1;

std::string LinkAliveFilePath(int slot)
{
#if defined(VBAM_LINK_FILE_SHM)
    // Next to the shared mapping, so every instance resolves the same file
    // (LinkFileShmUnlinkFiles removes these with the session).
    return LinkFileShmPath() + ".slot" + (char)('0' + slot);
#else
    char which[8];
    snprintf(which, sizeof(which), ".slot%d", slot);
    return LinkLockFilePath(which);
#endif
}

void LinkAliveAcquire(int slot)
{
    if (link_alive_fd >= 0)
        return;
    link_alive_fd = open(LinkAliveFilePath(slot).c_str(),
        O_RDWR | O_CREAT | O_CLOEXEC, 0666);
    if (link_alive_fd < 0)
        return;
    fchmod(link_alive_fd, 0666); // umask-proof; any user's instance may probe
    // Never blocks: slot allocation is serialized, and a previous owner's
    // lock died with its process. On failure this slot simply has no
    // liveness token; peers then treat it as alive and keep waiting.
    if (flock(link_alive_fd, LOCK_EX | LOCK_NB) != 0) {
        close(link_alive_fd);
        link_alive_fd = -1;
    }
}

void LinkAliveRelease()
{
    if (link_alive_fd >= 0) {
        close(link_alive_fd); // drops the flock with it
        link_alive_fd = -1;
    }
}

bool LinkPeerAlive(int slot)
{
    // A live owner holds LOCK_EX, so a non-blocking shared probe failing
    // proves the peer is alive, and the probe succeeding proves nobody
    // owns the slot. Can't-tell (no file, open failure) counts as alive:
    // better to keep waiting on a peer we cannot verify than to drop a
    // healthy one.
    int fd = open(LinkAliveFilePath(slot).c_str(), O_RDWR | O_CLOEXEC);
    if (fd < 0)
        return true;
    bool dead = (flock(fd, LOCK_SH | LOCK_NB) == 0);
    close(fd); // drops the probe lock
    return !dead;
}

#endif  // POSIX

// Acquire the linkmem structural lock, giving up after timeout_ms so a
// crashed peer that died holding the lock cannot wedge every other
// instance forever. Returns true only when the lock was actually taken;
// the caller must pass that result to LinkMemUnlock so a timed-out
// acquisition never posts a token it does not own.
bool LinkMemLock(int timeout_ms)
{
#if (defined __WIN32__ || defined _WIN32)
    if (linkmem_lock == NULL)
        return false;
    return WaitForSingleObject(linkmem_lock, timeout_ms) == WAIT_OBJECT_0;
#else
    if (linkmem_lock == LINK_SEM_FAILED)
        return false;
    if (link_sem_trywait(linkmem_lock) == 0)
        return true;
    uint32_t start = GetTickCount();
    while ((int)(GetTickCount() - start) < timeout_ms) {
        struct timespec ts = { 0, 200000 }; // 0.2 ms
        nanosleep(&ts, NULL);
        if (link_sem_trywait(linkmem_lock) == 0)
            return true;
    }
    return false;
#endif
}

void LinkMemUnlock(bool held)
{
    if (!held)
        return;
#if (defined __WIN32__ || defined _WIN32)
    if (linkmem_lock != NULL)
        ReleaseSemaphore(linkmem_lock, 1, NULL);
#else
    if (linkmem_lock != LINK_SEM_FAILED)
        link_sem_post(linkmem_lock);
#endif
}

// RAII wrapper for LinkMemLock/Unlock. Best-effort: if acquisition times
// out, held() is false and the region proceeds unguarded (degrading to the
// legacy racy behavior only in the crash-recovery corner) rather than
// deadlocking the emulator.
class LinkMemGuard {
    Link* link_;
    bool held_;

public:
    explicit LinkMemGuard(Link* link, int timeout_ms = 500)
        : link_(link), held_(link->LinkMemLock(timeout_ms)) {}
    ~LinkMemGuard() { link_->LinkMemUnlock(held_); }
    bool held() const { return held_; }
    LinkMemGuard(const LinkMemGuard&) = delete;
    LinkMemGuard& operator=(const LinkMemGuard&) = delete;
};

// Whether this GBA is in multiplayer mode, to take part in a transfer on the
// cable. In another mode it is not there for the others, and its registers are
// not the transfer's: the BIOS goes through the modes while it waits to be sent
// a game.
bool InMultiplayerMode()
{
    return GetSIOMode(READ16LE(&LinkIoMem()[COMM_SIOCNT]), READ16LE(&LinkIoMem()[COMM_RCNT]))
        == MULTIPLAYER;
}

// Normal mode on the cable: see internal/linkNormal.h.

// Whether the game starts a transfer as its master with this write to SIOCNT,
// which the register does not have yet.
bool StartsNormal(uint16_t value)
{
    return !linkid
        && link_normal::Starts(value, READ16LE(&LinkIoMem()[COMM_SIOCNT]), READ16LE(&LinkIoMem()[COMM_RCNT]));
}

void ResetNormal()
{
    normal_pending = normal_busy = false;
    normal_passed[0] = normal_passed[1] = 0;
}

// A transfer has ended for this slave: the word is in its register, if the game
// waits for it.
void NormalArrived()
{
    const uint32_t word = link_normal::Word(linkid, normal_word, normal_passed);
    normal_passed[1] = normal_passed[0];
    normal_passed[0] = normal_word;
    g_linkGBA->CPUTakeNormalWord(word, (normal_mode & link_normal::k32Bits) != 0);
}

int GetSIOMode(uint16_t siocnt, uint16_t rcnt)
{
    if (!(rcnt & 0x8000)) {
        switch (siocnt & 0x3000) {
        case 0x0000:
            return NORMAL8;
        case 0x1000:
            return NORMAL32;
        case 0x2000:
            return MULTIPLAYER;
        case 0x3000:
            return UART;
        }
    }

    if (rcnt & 0x4000)
        return JOYBUS;

    return GP;
}

// ---------------------------------------------------------------------------
// General-Purpose (GP) mode: RCNT[15:14] = 10 turns the four cable lines
// SC/SD/SI/SO into 4-bit GPIO (RCNT bits 0-3 data, 4-7 direction with
// 1 = output, bit 8 = serial IRQ on SI falling edge). Games use it to probe
// cable/peer presence and for custom protocols. The cable drivers exchange
// each side's committed RCNT and model the wires here.
//
// Wiring of a standard GBA<->GBA cable: SC<->SC and SD<->SD straight
// through, SO and SI crossed (each side's SO drives the other side's SI).
// All lines are pulled up: a wire nobody drives reads 1. With more than two
// IPC instances the shared lines are the wired-AND of every driver (the
// 2-player case degenerates to exactly the crossed cable; real >2-player GP
// wiring through multi cables is not modeled). The socket transport is
// 2-player-exact: slave<->slave GP state is not relayed.

// Which peer pin feeds each local pin: SC<-SC, SD<-SD, SI<-SO, SO<-SI.
static constexpr int kGpPeerPin[4] = { 0, 1, 3, 2 };

// Process-local GP session state. Deliberately not serialized in save
// states (like linktime/transfer_direction); it resets with Init*/Close*
// and resynchronizes on the next RCNT write or peer update.
// Set at the first completed lan-cable transfer; cleared on teardown.
bool sock_session_live = false;
// Socket slave: the ahead hold let go because the master is running
// without transfers; set until the master's next transfer start (see
// UpdateCableSocket).
bool sock_hold_released = false;
// Socket slave: GP state frames received from the master. Outside GP mode
// they are the master's keepalive (below); any one at all means the master
// sends them.
unsigned sock_master_gp_frames = 0;
// Socket slave: the master's keepalives since its last transfer start,
// each kSockKeepaliveTicks of its time; the ahead hold lets this side run
// as far past the cap.
int sock_master_keepalives = 0;
// Socket slave, against a master that never sent a keepalive (an older
// build): wall time without a word before the hold lets go anyway.
static constexpr int kSockHoldDryMs = 1000;
// Socket master: emulated ticks since its last transfer start. Past
// kSockKeepaliveTicks it tells the slaves it is running but has nothing to
// send, with a GP state frame of its current RCNT: every receiver since
// GP mode was added caches it and goes on, and a slave holding for the
// master's next transfer lets go. Silence then means the master is not
// running (a modal dialog, a dragged or minimized window), and the slave
// stays frozen with it -- the synched pause, as on the IPC link.
int sock_master_quiet_ticks = 0;
bool sock_master_streamed = false;
static constexpr int kSockKeepaliveTicks = 4 * (TICKS_PER_SECOND / 60);
bool gp_prev_si = false;
bool gp_prev_si_valid = false; // suppresses a phantom edge on entry
bool gp_mode_active = false;   // last committed RCNT was GP mode
uint16_t gp_peer_rcnt[4];      // socket: last state received per player
uint16_t gp_last_sent = 0;     // socket: last state we transmitted
int gp_poll_ticks = 0;         // socket: receive-poll throttle
bool gp_socket_sent_initial = false;

void GpResetState()
{
    gp_prev_si = false;
    gp_prev_si_valid = false;
    gp_mode_active = false;
    for (int i = 0; i < 4; i++)
        gp_peer_rcnt[i] = 0;
    gp_last_sent = 0;
    gp_poll_ticks = 0;
    gp_socket_sent_initial = false;
}

// Recompute the local input pins from the peers' published RCNT values.
// Rewrites ONLY data bits 0-3 whose direction bit says input; output-pin
// data, direction, IRQ-enable, and mode bits pass through untouched (an
// output pin reads back its own latch on hardware). A peer whose published
// RCNT is not GP mode contributes no drive -- its pins belong to its SIO
// engine -- which is also what makes mode transitions safe: leaving GP mode
// publishes a non-GP value and the peers stop honoring our old levels.
uint16_t GpMergeInputs(uint16_t my, const uint16_t* peers, int npeers)
{
    uint16_t out = my;
    for (int pin = 0; pin < 4; pin++) {
        if (my & (1 << (pin + 4)))
            continue; // output: the latch reads back, never rewritten
        int level = 1; // pull-up default
        for (int p = 0; p < npeers; p++) {
            const uint16_t pr = peers[p];
            if ((pr >> 14) != 2)
                continue; // peer not in GP mode: not driving
            const int pp = kGpPeerPin[pin];
            if (pr & (1 << (pp + 4)))
                level &= (pr >> pp) & 1; // wired-AND of all drivers
        }
        out = (uint16_t)((out & ~(1 << pin)) | (level << pin));
    }
    return out;
}

// Commit a merged RCNT and deliver the SI falling-edge IRQ. Called only
// from the LinkUpdate paths, never from the register-write handler: an IRQ
// raised synchronously inside the write could be discarded by a BIOS
// IntrWait the game is just entering (see CPURaiseSioIRQ's contract).
void GpCommitMerged(uint16_t merged)
{
    if (merged != READ16LE(&LinkIoMem()[COMM_RCNT]))
        UPDATE_REG(COMM_RCNT, merged);

    const bool si = (merged >> 2) & 1;
    if ((merged & 0x0100) && !(merged & 0x40) // IRQ enabled, SI is an input
        && gp_prev_si_valid && gp_prev_si && !si)
        g_linkGBA->CPURaiseSioIRQ();
    gp_prev_si = si;
    gp_prev_si_valid = true;
}

// Peers currently attached to the IPC session, by their published RCNT.
int GpIpcCollectPeers(uint16_t peers[4])
{
    int n = 0;
    const int f = linkmem->linkflags;
    for (int i = 0; i < 4; i++) {
        if (i == linkid || !(f & (1 << i)))
            continue;
        peers[n++] = linkmem->gp_rcnt[i];
    }
    return n;
}

// A CPU write to RCNT was committed; publish it to the IPC session.
// gp_rcnt[linkid] is a single aligned word with exactly one writer (us), so
// no LinkMemGuard -- same discipline as the per-tick lastlinktime reads.
void GpIpcRcntWritten(uint16_t value)
{
    if (!linkmem)
        return;

    linkmem->gp_rcnt[linkid] = value;

    // Refresh our input pins immediately so a write-then-read sequence sees
    // current peer state. Data bits only: no IRQ, no gp_prev_si update --
    // edge delivery stays in the update path (see GpCommitMerged).
    if ((value >> 14) == 2) {
        uint16_t peers[4];
        const int n = GpIpcCollectPeers(peers);
        const uint16_t merged = GpMergeInputs(value, peers, n);
        if (merged != READ16LE(&LinkIoMem()[COMM_RCNT]))
            UPDATE_REG(COMM_RCNT, merged);
    }
}

// Per-tick GP servicing for the IPC cable driver (local RCNT is GP mode).
void GpIpcUpdate()
{
    if (!linkmem)
        return;

    // GP mode has no multiplayer transfer in flight; abandon any
    // half-finished cycle from before the mode switch. Peers' waits on
    // linksync[] are bounded by linktimeout, so nobody blocks forever.
    transfer_direction = 0;

    uint16_t peers[4];
    const int n = GpIpcCollectPeers(peers);
    GpCommitMerged(GpMergeInputs(READ16LE(&LinkIoMem()[COMM_RCNT]), peers, n));
}

LinkMode GetLinkMode()
{
    if (linkDriver && gba_connection_state == LINK_OK)
        return linkDriver->mode;
    else
        return LINK_DISCONNECTED;
}

// A network session whose connection dropped: the client connects to the
// server again, and the server waits for its players to come back, until the
// link is closed (CloseLink). Driven by CheckLinkConnection.
bool link_reconnecting = false;

bool IsLinkReconnecting()
{
    return link_reconnecting && linkDriver != nullptr;
}

LinkMode GetOpenLinkMode()
{
    if (IsLinkReconnecting())
        return linkDriver->mode;
    return GetLinkMode();
}

bool LinkHasOtherPlayer()
{
    switch (GetOpenLinkMode()) {
    case LINK_DISCONNECTED:
        return false;
    case LINK_CABLE_IPC:
    case LINK_RFU_IPC:
    case LINK_GAMEBOY_IPC:
        return linkmem != NULL && (linkmem->linkflags & ~(1 << vbaid)) != 0;
    default:
        return true;
    }
}

bool GetLinkServerHost(char* const host, size_t size)
{
    if (host == NULL || size == 0) {
        return false;
    }

    host[0] = '\0';

    if (linkDriver && linkDriver->mode == LINK_GAMECUBE_DOLPHIN) {
#if __STDC_WANT_SECURE_LIB__
        strncpy_s(host, size, joybusHostAddr.toString().c_str(), size);
#else
        strncpy(host, joybusHostAddr.toString().c_str(), size);
#endif
    } else if (lanlink.server) {
        if (IP_LINK_BIND_ADDRESS == "*") {
            auto local_addr = sf::IpAddress::getLocalAddress();
            if (local_addr) {
#if __STDC_WANT_SECURE_LIB__
                strncpy_s(host, size, local_addr.value().toString().c_str(), size);
#else
                strncpy(host, local_addr.value().toString().c_str(), size);
#endif
            } else {
                return false;
            }
        } else {
#if __STDC_WANT_SECURE_LIB__
            strncpy_s(host, size, IP_LINK_BIND_ADDRESS.c_str(), size);
#else
            strncpy(host, IP_LINK_BIND_ADDRESS.c_str(), size);
#endif
        }
    }
    else {
#if __STDC_WANT_SECURE_LIB__
        strncpy_s(host, size, lc.serveraddr.toString().c_str(), size);
#else
        strncpy(host, lc.serveraddr.toString().c_str(), size);
#endif
    }

    // strncpy does not NUL-terminate a source exactly `size` bytes long.
    host[size - 1] = '\0';

    return true;
}

bool SetLinkServerHost(const char* host)
{
    sf::IpAddress addr{0};

    auto resolved = sf::IpAddress::resolve(host);
    if (!resolved) {
        return false;
    }
    addr = resolved.value();
    lc.serveraddr = addr;
    joybusHostAddr = addr;

    return true;
}

int GetLinkPlayerId()
{
    // A button press client's save is its own game's, sent to the server and
    // back: the frontends name battery files after the player otherwise.
    if (GetLinkMode() == LINK_DISCONNECTED || LinkButtonsClientActive()) {
        return -1;
    } else if (linkid > 0) {
        return linkid;
    } else {
        return vbaid;
    }
}

void SetLinkTimeout(int value)
{
    linktimeout = value;
}

void EnableLinkServer(bool enable, int numSlaves)
{
    lanlink.server = enable;
    lanlink.numslaves = (uint16_t)numSlaves;
}

void EnableSpeedHacks(bool enable)
{
    lanlink.speed = enable;
}

void BootLink(int m_type, const char* hostAddr, bool m_hacks, int m_numplayers)
{
    (void)m_numplayers; // unused param
    if (linkDriver) {
        // Connection has already been established
        return;
    }

    LinkMode mode = (LinkMode)m_type;

    if (mode == LINK_DISCONNECTED || mode == LINK_CABLE_SOCKET || mode == LINK_RFU_SOCKET || mode == LINK_GAMEBOY_SOCKET) {
        return;
    }

    // Close any previous link
    CloseLink();

    bool needsServerHost = (mode == LINK_GAMECUBE_DOLPHIN);

    if (needsServerHost) {
        bool valid = SetLinkServerHost(hostAddr);
        if (!valid) {
            return;
        }
    }

    EnableSpeedHacks(m_hacks);

    // Init link
    ConnectionState state = InitLink(mode);

    if (!linkDriver->uses_socket) {
        // The user canceled the connection attempt
        if (state == LINK_ABORT) {
            CloseLink();
            return;
        }

        // Something failed during init
        if (state == LINK_ERROR) {
            return;
        }
    } else {
        CloseLink();
        return;
    }
}

//////////////////////////////////////////////////////////////////////////
// Probably from here down needs to be replaced with SFML goodness :)
// tjm: what SFML goodness?  SFML for network, yes, but not for IPC

ConnectionState InitLink(LinkMode mode, GB* gb = nullptr, GBA* gba = nullptr)
{
    if (mode == LINK_DISCONNECTED)
        return LINK_ABORT;

    // Do nothing if we are already connected
    if (GetOpenLinkMode() != LINK_DISCONNECTED) {
        systemMessage(0, N_("Error, link already connected"));
        return LINK_ERROR;
    }

    if (!buttons_host)
        LinkButtonsClientSetGame(gb, gba);

    // A button press server: all the games run here, linked over IPC, and a
    // thread for each other player takes one from the network
    // (linkButtons.cpp).
    if (!buttons_host && lanlink.server && LinkButtonsServerEnabled()
        && LinkButtonsIpcMode(mode) != LINK_DISCONNECTED) {
        if (lanlink.numslaves < 1 || lanlink.numslaves > 3) {
            systemMessage(0, N_("Button press mode links two to four players."));
            return LINK_ERROR;
        }
        const ConnectionState state = LinkButtonsServerStart(mode, lanlink.numslaves);
        if (state == LINK_ERROR) {
            CloseLink();
            return LINK_ERROR;
        }
        gba_connection_state = state;
        return state;
    }

    // The Game Boy's cable has two ends; its server would take the players
    // and then never transfer. More are on a Four Player Adapter, whose
    // bytes would each wait for all the players in the link protocol mode.
    // The dialogs do not offer it.
    if (mode == LINK_GAMEBOY_SOCKET && lanlink.server && lanlink.numslaves != 1
        && !(rollback_enabled && lanlink.numslaves >= 2 && lanlink.numslaves <= 3)) {
        systemMessage(0, N_("Three or four Game Boy players need the rollback or the button press mode."));
        return LINK_ERROR;
    }

    // Find the link driver
    linkDriver = NULL;
    for (uint8_t i = 0; i < sizeof(linkDrivers) / sizeof(linkDrivers[0]); i++) {
        if (linkDrivers[i].mode == mode) {
            linkDriver = &linkDrivers[i];
            break;
        }
    }

    if (!linkDriver || !linkDriver->connect) {
        systemMessage(0, N_("Unable to find link driver"));
        return LINK_ERROR;
    }

#ifdef _WIN32
    // Raised before connect() so the handshake waits already run at 1 ms
    // granularity; restored in CloseLink (every failure path below funnels
    // through it).
    LinkRaiseTimerResolution();
#endif

    // Connect the link
    gba_connection_state = (this->*linkDriver->connect)();

    if (gba_connection_state == LINK_ERROR) {
        CloseLink();
    }

    return gba_connection_state;
}

bool LinkOwnsNormalSio(GBA& gba, uint16_t siocnt)
{
    if (!linkDriver || !linkDriver->start || gba_connection_state != LINK_OK)
        return false;
    g_linkGBA = &gba;
    if (linkDriver->mode != LINK_RFU_IPC && linkDriver->mode != LINK_RFU_SOCKET)
        return false;
    return GetSIOMode(siocnt, READ16LE(&LinkIoMem()[COMM_RCNT])) == NORMAL32;
}

bool LinkGroundsNormalInput() const
{
    if (!linkDriver || gba_connection_state != LINK_OK || linkid)
        return false;
    if (linkDriver->mode == LINK_CABLE_IPC)
        return linkmem->numgbas > 1;
    return linkDriver->mode == LINK_CABLE_SOCKET && lanlink.numslaves > 0;
}

// The link observer (gbaLink.h) and its clock.
LinkObserver link_observer = nullptr;
uint64_t link_observer_clock = 0;

void SetLinkObserver(LinkObserver observer)
{
    link_observer = observer;
    link_observer_clock = 0;
}

uint64_t GetLinkObserverClock()
{
    return link_observer_clock;
}

void LinkObserveWrite(GBA&, uint16_t addr, uint16_t value)
{
    if (link_observer == nullptr)
        return;
    LinkObservation e = {};
    e.kind = LINK_OBSERVED_WRITE;
    e.clock = link_observer_clock;
    e.addr = addr;
    e.value = value;
    link_observer(e);
}

// A cable transfer has just been committed to SIOCNT and SIOMULTI0-3.
void LinkObserveCommit()
{
    if (link_observer == nullptr)
        return;
    LinkObservation e = {};
    e.kind = LINK_OBSERVED_COMMIT;
    e.clock = link_observer_clock;
    e.value = READ16LE(&LinkIoMem()[COMM_SIOCNT]);
    for (int i = 0; i < 4; i++)
        e.multi[i] = READ16LE(&LinkIoMem()[COMM_SIOMULTI0 + 2 * i]);
    link_observer(e);
}

// A Game Boy byte has gone through the link: `sent` went out and `got`
// came in, on an exchange this game clocked (gbStartLink: LINK_OBSERVED_
// GB_EXCHANGE, `answered` false when the peer never answered and the link
// made up 0xff) or one the peer clocked (gbLinkUpdate: LINK_OBSERVED_GB_
// RECEIVE).
bool gb_exchange_answered = false;

void LinkObserveGB(LinkObservedKind kind, uint8_t sent, uint8_t got,
    bool answered)
{
    if (link_observer == nullptr)
        return;
    LinkObservation e = {};
    e.kind = kind;
    e.clock = link_observer_clock;
    e.addr = answered ? 1 : 0;
    e.value = sent;
    e.multi[0] = got;
    link_observer(e);
}

void StartLink(GBA& gba, uint16_t siocnt)
{
    LinkObserveWrite(gba, COMM_SIOCNT, siocnt);

    // Only drive a real transfer once the connection is fully established.
    // The socket connect handshake runs inside a modal dialog that pumps
    // the wx event loop, so emuMain (hence StartLink) can fire while the
    // link is still LINK_NEEDS_UPDATE; dispatching to the driver then would
    // touch half-open sockets and shared state mid-handshake.
    if (!linkDriver || !linkDriver->start || gba_connection_state != LINK_OK) {
        // Stand-alone (no real link cable) fallback. Some games rely on
        // SIOCNT being updated so they don't hang; the shared helper
        // commits the write with proper hardware-side masking (also used
        // by the NO_LINK / libretro build — see gba.cpp).
        gba.SioStandaloneSiocntWrite(siocnt);
        return;
    }

    g_linkGBA = &gba;
    (this->*linkDriver->start)(siocnt);
}

ConnectionState ConnectLinkUpdate(char* const message, size_t size)
{
    message[0] = '\0';

    if (!buttons_host && linkDriver && gba_connection_state == LINK_NEEDS_UPDATE
        && LinkButtonsServerPending()) {
        gba_connection_state = LinkButtonsServerUpdate(message, size);
        return gba_connection_state;
    }

    if (!linkDriver || !linkDriver->connectUpdate || gba_connection_state != LINK_NEEDS_UPDATE) {
        gba_connection_state = LINK_ERROR;
        snprintf(message, size, N_("Link connection does not need updates."));

        return LINK_ERROR;
    }

    gba_connection_state = (this->*linkDriver->connectUpdate)(message, size);

    return gba_connection_state;
}

void StartGPLink(GBA& gba, uint16_t value)
{
    if (linkDriver)
        g_linkGBA = &gba;
    LinkObserveWrite(gba, COMM_RCNT, value);

    // The register-commit part (RCNT masking + the multiplayer-mode SIOCNT
    // status bits) is shared with the NO_LINK / libretro build — see
    // SioStandaloneRcntWrite in gba.cpp.
    value = gba.SioStandaloneRcntWrite(value, linkid);

    // The rest is the link's, for the game on it: another GBA, with no link
    // open, leaves it alone (GpResetState() starts it with a link).
    if (!linkDriver)
        return;

    // Publish the committed register to cable peers before the !value
    // early-out below: writing 0 *leaves* GP mode, and the peers must see
    // the departure or they would keep honoring our last driven levels.
    // (The multiplayer paths' own RCNT status writes are direct UPDATE_REGs
    // that never come through here, so the published value always reflects
    // the last CPU write — the correct hardware model.)
    switch (GetLinkMode()) {
    case LINK_CABLE_IPC:
        GpIpcRcntWritten(value);
        break;
    case LINK_CABLE_SOCKET:
        if (rollback_cable_)
            rollback_cable_->PinsWritten(gba, value);
        else
            GpSocketRcntWritten(value);
        break;
    default:
        break;
    }

    if (!value) {
        gp_mode_active = false;
        return;
    }

    const bool now_gp = GetSIOMode(READ16LE(&gba.g_ioMem[COMM_SIOCNT]), value) == GP;
    if (now_gp && !gp_mode_active)
        gp_prev_si_valid = false; // fresh GP entry: no phantom SI edge
    gp_mode_active = now_gp;

    if (now_gp && GetLinkMode() == LINK_RFU_IPC)
        rfu_state = RFU_INIT;
}

// Deferred link teardown.
//
// Several socket I/O helpers (CableServer/CableClient::Recv, the GB link's,
// and RFUClient::Recv) detect a dropped peer while they are running *inside*
// a linkDriver->update / gbStartLink / gbLinkUpdate call. Calling CloseLink()
// from there is re-entrant: it nulls linkDriver and disconnects the very
// sockets the caller is about to keep touching. Instead they request a
// close, and the real CloseLink() runs at a safe point between emulation
// steps (top of LinkUpdate / CheckLinkConnection / the GB serial hooks).
bool link_close_pending = false;

void RequestLinkClose()
{
    link_close_pending = true;
}

// True once a disconnect has been observed, even before CloseLink() has run,
// so an in-flight exchange bails out immediately instead of issuing another
// socket op on a dead connection.
bool LinkIsClosing()
{
    return link_close_pending || GetLinkMode() == LINK_DISCONNECTED;
}

bool LinkModeReconnects(LinkMode mode)
{
    return mode == LINK_CABLE_SOCKET || mode == LINK_RFU_SOCKET
        || mode == LINK_GAMEBOY_SOCKET;
}

// A dropped network session reconnects (see link_reconnecting); anything
// else closes.
void ProcessDeferredLinkClose()
{
    if (link_close_pending) {
        link_close_pending = false;
        if (LinkModeReconnects(GetLinkMode()))
            BeginLinkReconnect();
        else
            CloseLink();
    }
}

// See the declaration next to kPeerAliveProbeMs for the rationale. Blocking
// here is deliberate: it freezes this instance's emulated time so its game
// never observes the peer's stall -- exactly what a physical cable does.
// There is NO wall-clock ceiling on the wait: a healthy-but-stalled peer is
// waited out indefinitely on every platform. Only a peer that left the
// session (flag cleared) or whose process died (liveness probe) ends it.
bool WaitForLinkToken(int sem_index, uint8_t peer_mask)
{
    if (peer_mask == 0)
        return false; // no live peers to wait for
    const int probe_ms = linktimeout > 0 ? linktimeout : 1;
    int since_alive_probe_ms = 0;
    for (;;) {
        if (WaitForSingleObject(linksync[sem_index], probe_ms) != WAIT_TIMEOUT)
            return true;
        if (wait_hook)
            wait_hook();
        if (LinkIsClosing())
            return false;
        if ((linkmem->linkflags & peer_mask) != peer_mask)
            return false; // peer left the session cleanly
        since_alive_probe_ms += probe_ms;
        if (since_alive_probe_ms >= kPeerAliveProbeMs) {
            since_alive_probe_ms = 0;
            for (int slot = 0; slot < 4; slot++) {
                if ((peer_mask & (1 << slot)) && !LinkPeerAlive(slot)) {
                    CableTrace("ipc wait: peer %d process died, giving up",
                        slot);
                    return false;
                }
            }
        }
    }
}

void LinkUpdate(GBA& gba, int ticks)
{
    // Perform any close requested by a socket helper on the previous step,
    // before touching linkDriver again.
    ProcessDeferredLinkClose();

    if (!linkDriver || !linkDriver->update) {
        return;
    }
    g_linkGBA = &gba;

    // Don't step transfers until the connection is fully established. The
    // socket connect handshake pumps the wx event loop from a modal dialog,
    // so this can be reached mid-handshake (state == LINK_NEEDS_UPDATE).
    if (gba_connection_state != LINK_OK) {
        return;
    }

    // this actually gets called every single instruction, so keep default
    // path as short as possible

    linktime += ticks;
    link_observer_clock += (uint64_t)ticks;

    (this->*linkDriver->update)(ticks);

    // update() may have flagged a dropped peer; tear it down now, out of
    // the driver dispatch.
    ProcessDeferredLinkClose();
}

// How long a transfer whose connection dropped waits for it to be resumed,
// holding the emulation, before it lets the game run on (the frontends then
// hold it between frames). A resume takes a few round trips.
static constexpr int kLinkResumeWaitMs = 10000;

void CheckLinkConnection()
{
    // Button press mode: the connection is the server's to watch.
    if (buttons_host) {
        // Player 2's: the session and its messages are player 1's link's.
        ProcessDeferredLinkClose();
        return;
    }
    // A button press client that lost the server reconnects as the link
    // mode's clients do (BeginLinkReconnect()), showing the last picture
    // meanwhile, until the link is closed or another game is loaded.
    if (LinkButtonsClientActive() && !IsLinkReconnecting()) {
        if (!LinkButtonsClientPoll()) {
            if (LinkButtonsClientReconnects() && linkDriver && LinkModeReconnects(linkDriver->mode))
                BeginLinkReconnect();
            else
                CloseLink();
        }
        return;
    }
    if (LinkButtonsServerEnabled() && GetLinkMode() != LINK_DISCONNECTED
        && !LinkButtonsServerPoll()) {
        CloseLink();
        return;
    }
    // The rollback link watches its connection between frames itself.
    if (rollback_) {
        ProcessDeferredLinkClose();
        return;
    }

    ProcessDeferredLinkClose();
    link_upnp::DeliverMessages();

    if (IsLinkReconnecting()) {
        LinkReconnectStep();
        return;
    }

    LinkResumePoll();
    ProcessDeferredLinkClose(); // a resume given up: the session starts over
    if (IsLinkReconnecting() || IsLinkResuming())
        return;

    if (GetLinkMode() == LINK_CABLE_SOCKET) {
        if (linkid && !lc.transferring) {
            // Idle probe, throttled: what it watches for -- a dead
            // connection or the master's first start frame -- needs no
            // frame-accurate latency, and on Windows its selector wait
            // costs about a millisecond a call (1 ms timer granularity),
            // which adds up across frames. Four frames of latency is
            // still immediate by eye. The millisecond budget keeps a
            // selector that reports an idle socket ready (Windows does)
            // from costing the full frame receive.
            if ((idle_probe_div++ & 3) == 0)
                lc.CheckConn(2);
        }
    }

    ProcessDeferredLinkClose();
}

void CloseLink(void)
{
#ifdef _WIN32
    // Balanced with the raise in InitLink; a no-op when never raised, so
    // it is safe ahead of the driver check below.
    LinkRestoreTimerResolution();
#endif

    link_reconnecting = false;

    if (rollback_) {
        rollback_->Goodbye();
        EndRollback();
    }
    client_rollback = false;

    if (!buttons_host)
        LinkButtonsClientEnd();

    if (linkDriver && linkDriver->close) {
        (this->*linkDriver->close)();
        linkDriver = NULL;
    }
    // After the IPC link player 2 is on is closed, so that player 2 sees
    // this player leave rather than stop answering.
    if (!buttons_host) {
        LinkButtonsServerStop();
        LinkButtonsClientRestartGame();
    }

    return;
}

// ---------------------------------------------------------------------------
// Socket I/O discipline.
//
// The connect handshake runs fully non-blocking (it is polled from a modal
// UI dialog every 50 ms and must never stall a tick). Once a connection is
// established the sockets run *blocking*: an SFML blocking send() loops
// internally until everything is written (Partial is unreachable), and every
// receive below is guarded by a selector wait with a bounded budget so a
// stalled peer can cost the emulator thread at most ~50 ms per call.

// Every link protocol here is a request/response exchange of tiny frames
// (4-12 bytes, thousands per second in-game). With Nagle enabled the OS
// holds each frame until the previous one is ACKed, and the peer's delayed
// ACK stretches that to tens of milliseconds per exchange -- on Windows the
// classic Nagle + 200 ms delayed-ACK interaction made the LAN link crawl no
// matter how fast both emulators ran, the socket-transport twin of the
// 15.6 ms timer-tick crawl fixed by LinkRaiseTimerResolution. Latency beats
// throughput on a link cable; disable Nagle on every established socket.
void LinkSetNoDelay(sf::TcpSocket& sock)
{
    const int one = 1;
    setsockopt(sock.getNativeHandle(), IPPROTO_TCP, TCP_NODELAY,
        (const char*)&one, sizeof(one));
}

void GetLinkSocketNoDelay(int* sockets, int* nodelay)
{
    *sockets = *nodelay = 0;
    auto check = [&](sf::TcpSocket& sock) {
        if (sock.getRemotePort() == 0) // not connected
            return;
        (*sockets)++;
        int on = 0;
#if defined(_WIN32)
        int len = sizeof(on);
#else
        socklen_t len = sizeof(on);
#endif
        if (getsockopt(sock.getNativeHandle(), IPPROTO_TCP, TCP_NODELAY,
                (char*)&on, &len) == 0 && on)
            (*nodelay)++;
    };
    check(lanlink.tcpsocket.socket());
    // The cable server's slaves are [1..3], the wireless server's [1..4].
    for (int i = 1; i <= 3; i++)
        check(ls.tcpsocket[i].socket());
    for (int i = 1; i <= 4; i++)
        check(rfu_server.tcpsocket[i].socket());
}

// The canonical goodbye frame: 4 bytes, length + marker, zero padding. Sent
// in both directions with no reply round-trip -- a dying or dead peer can't
// be counted on to answer, and waiting for one used to block the emulator.
void SendGoodbye(LinkStream& sock)
{
    char goodbye[4] = { 4, (char)kLinkGoodbyeByte, 0, 0 };
    (void)sock.Send(goodbye, sizeof(goodbye));
}

// A failed send is the only way an idle endpoint notices a vanished peer
// (there may be nothing to receive for a long time); flag the close here.
// A connection that can be resumed is not failed by a drop: what is sent
// meanwhile waits for the resume (see LinkStream).
void LinkSend(LinkStream& sock, const void* data, size_t size)
{
    if (!sock.Send(data, size))
        RequestLinkClose();
}

enum class RecvResult { Ok, Timeout, Dropped, Suspended };

RecvResult ToRecvResult(LinkStream::Result r)
{
    switch (r) {
    case LinkStream::Result::Ok:
        return RecvResult::Ok;
    case LinkStream::Result::Timeout:
        return RecvResult::Timeout;
    case LinkStream::Result::Suspended:
        return RecvResult::Suspended;
    case LinkStream::Result::Dropped:
    default:
        return RecvResult::Dropped;
    }
}

// How long the rest of a frame may take once its length byte is in.
static constexpr int kLinkFrameRestMs = 1000;

// Whether a frame of the cable protocol starts with these two bytes: the
// goodbye and a General-Purpose-mode state, 4 bytes either way; a transfer
// from the master, whose length is the number of players' and whose second
// byte is its speed; or a slave's word, whose second byte is its number.
bool CableFrameValid(uint8_t len, uint8_t kind, bool from_master) const
{
    if (len == 4 && (kind == kLinkGoodbyeByte || kind == kLinkGpByte))
        return true;
    if (from_master) {
        return (len == 6 + 2 * lanlink.numslaves && kind <= 3)
            || (len == kLinkNormalSize && kind == kLinkNormalByte);
    }
    return len == 4 && (kind & ~0x0c) == 0 && kind != 0;
}

// One frame of the cable protocol, length byte first: a slave's (always 4
// bytes) or the master's (4, 8, 10, 12 or 16; any_length). The length byte may
// take up to first_ms, the rest up to rest_ms. A frame is taken whole or not
// at all: one that is not all in yet stays in the stream for the next call
// (a timeout mid-frame used to leave the stream misaligned, and counted as
// a dropped player). What is no frame is passed over, to where one begins.
RecvResult ReceiveCableFrame(LinkStream& sock, char* buf, bool any_length,
    int first_ms, int rest_ms)
{
    LinkStream::Result r = LinkStream::Result::Ok;
    uint8_t len = 0;
    int skipped = 0;
    for (;;) {
        r = sock.Fill(1, first_ms);
        if (r != LinkStream::Result::Ok)
            break;
        len = sock.Data()[0];
        if (len == 4 || (any_length && (len == 8 || len == 10 || len == 12 || len == kLinkNormalSize))) {
            r = sock.Fill(2, rest_ms);
            if (r != LinkStream::Result::Ok)
                break;
            if (CableFrameValid(len, sock.Data()[1], any_length))
                break;
        }
        sock.Consume(1);
        skipped++;
    }
    if (skipped)
        CableTrace("sock[%d] passed over %d bytes that are no frame", linkid, skipped);
    if (r != LinkStream::Result::Ok)
        return ToRecvResult(r);
    r = sock.Fill(len, rest_ms);
    if (r != LinkStream::Result::Ok)
        return ToRecvResult(r);
    memcpy(buf, sock.Data(), len);
    sock.Consume(len);
    return RecvResult::Ok;
}

// A General-Purpose-mode state frame (see kLinkGpByte).
void SendGpFrame(LinkStream& sock, uint16_t rcnt)
{
    char frame[4] = { 4, (char)kLinkGpByte, (char)(rcnt & 0xff), (char)(rcnt >> 8) };
    LinkSend(sock, frame, sizeof(frame));
}

// A CPU write to RCNT was committed; publish it to the socket session.
// Send-on-change only, and only while GP mode is involved on our side (the
// value entering or leaving GP mode both matter to the peers); blocking
// sends from a register write match StartCableSocket's existing behavior.
void GpSocketRcntWritten(uint16_t value)
{
    // The rollback link's stream is its own (no general-purpose mode).
    if (gba_connection_state != LINK_OK || rollback_)
        return;
    if (value == gp_last_sent)
        return;
    if ((value >> 14) != 2 && (gp_last_sent >> 14) != 2)
        return;

    gp_last_sent = value;
    if (linkid) {
        SendGpFrame(lanlink.tcpsocket, value);
    } else {
        for (int i = 1; i <= lanlink.numslaves; i++)
            SendGpFrame(ls.tcpsocket[i], value);
    }
}

// Client-side connect handshake state (see InitSocket/ConnectUpdateSocket).
sf::Clock connect_clock;
bool client_handshake_connected = false;
bool connect_attempt_failed = false;
int32_t last_connect_attempt_ms = 0;
// The client keeps trying to reach the server for as long as the user
// lets it: the connect poll runs inside a cancellable progress dialog, so
// a wall-clock deadline would only second-guess the user (who may well
// have started the client before the server on purpose). Attempts are
// merely paced.
static constexpr int kConnectRetryMs = 500;

// Accumulated missed-frame time in UpdateCableSocket, kept only for
// tracing. A stalled peer never times the link out (a real cable doesn't);
// only a real disconnect (goodbye frame, TCP drop, failed send) ends the
// session.
int missed_recv_ms = 0;

// Tick accumulator for the cable slave's idle poll for the master's next
// start frame (see UpdateCableSocket).
int cable_poll_ticks = 0;

// The Game Boy link on a socket. Every transfer is a three-byte frame: its
// kind, a sequence number and the byte:
//
//   request  the side whose game clocked the transfer (internal clock,
//            gbStartLink) sends its byte, numbered;
//   reply    the side listening (external clock, gbLinkUpdate) answers it
//            with its own byte and the request's number;
//   busy     a side that is clocking itself when the other's request comes
//            answers it so, and neither gets the other's byte: two clock
//            masters on a real cable shift in nothing from each other.
//
// The numbers let a side tell its exchange's reply from one that came too
// late for an earlier exchange (which timed out and gave its game 0xff),
// whatever each game has done since; without them a late reply was taken
// for the next byte's and the two games stayed a byte apart. The kinds let
// a request be told from a reply when both games clock at once, which used
// to hand each the other's byte (both then took the listener's part and
// waited for each other). One peer only (numslaves == 1).
enum : uint8_t {
    kGBFrameRequest = 0x01,
    kGBFrameReply = 0x02,
    kGBFrameBusy = 0x03,
    // Sessions both ends of which speak the resumable protocol (see
    // LinkStream) have two more: the peer stopping the link (goodbye; a
    // drop is resumed now, so the end of a session has to be said), and
    // the sender's link time (see the lockstep below), five bytes: the
    // kind and the time, little-endian.
    kGBFrameGoodbye = 0x04,
    kGBFrameTime = 0x05,
};

// The Game Boy link's lockstep (sessions on the resumable protocol). Each
// transfer costs the clocking side a round trip, during which its emulation
// waits (GBLinkExchange) while the other side's ran on: over a few
// milliseconds of latency that put one game seconds ahead of the other
// within a block transfer, and Pokémon Crystal gave the session up (the
// Cable Club check-in, the trade) -- the listening game timed out, or went
// back to trying to clock itself. On a cable both run on one clock. So
// each side tells the other its emulated time every quarter frame, and
// neither runs more than a window past the other's: a frame while the link
// is in use, half a second otherwise (so the games keep their speed over a
// long round trip when nothing goes over the link). The time is counted in
// half machine cycles, the same at either CPU speed: a frame is 35112.
//
// Over the lockstep a request is answered by its time: a side that has not
// been listening for two frames since the other's request was made answers
// busy (on a cable that transfer shifted in nothing), so a clocking side
// never waits long for an answer. A cable would want it listening at the
// very moment; two frames let a game that listens every other frame
// (Pokémon Crystal, finding who drives the link) take a request made in
// its clocking frame. Longer slack let the listening side run that far
// past the clocking one at each of its transfers, which it waits out
// frozen: eight frames put Crystal's two games seven apart, where every
// request came while the other game was clocking. A side whose
// peer says nothing for a quarter of a second (paused, stalled, its
// connection being resumed) stops waiting for it; once it speaks again,
// the time it ran on is skipped (see skipped), and the two are in step
// from there.
static constexpr int32_t kGBFrameTicks = 35112;
static constexpr int32_t kGBTimeQuantum = kGBFrameTicks / 4;
static constexpr int32_t kGBWindowActive = kGBFrameTicks;
static constexpr int32_t kGBWindowIdle = 30 * kGBFrameTicks;
static constexpr int32_t kGBActiveSpan = 120 * kGBFrameTicks;
static constexpr int32_t kGBNotListening = 2 * kGBFrameTicks;
static constexpr int kGBDryMs = 250;
// A game that runs as fast as it can (fast forward, a peer gone quiet) would
// tell its time thousands of times a second and fill a slow connection with
// it, behind which its answers then waited for seconds: at most
// kGBTimesASecond, four times what a game at the console's speed tells, and
// kGBTimesAtOnce at once, since a frontend runs a frame in a burst.
static constexpr int kGBTimesASecond = 1000;
static constexpr int kGBTimesAtOnce = 32;

struct {
    uint8_t seq;            // our last request's number
    // The peer's requests for this game to answer when it listens, oldest
    // first: each is answered, in turn (one the peer has given up on gets
    // a reply it drops by its number).
    struct Request {
        uint8_t seq, data;
        uint32_t time;      // when it was made, on our clock
    } requests[16];
    unsigned req_head, req_count;
    // The latest answer (reply or busy) to one of our requests.
    bool answered;
    uint8_t answer_kind, answer_seq, answer_data;
    // The lockstep.
    bool lockstep;
    uint32_t time;          // our link time
    uint32_t sent_time;     // the last time we told the peer
    double time_credit;     // times it may tell now (see GBLinkTimeDue)
    sf::Clock credit_clock; // since that was worked out
    uint32_t pumped_time;   // when what the peer sent was last taken in
    uint32_t active_until;  // the link is in use until this time
    bool peer_known;        // the peer has told us its time
    bool rebase;            // a quiet peer let us run on (see gbLinkTick)
    // What this side has run on past the peer in the times it let it go
    // (a quiet peer): the time told the peer leaves it out, so the two
    // compare the same pair of times. Only the side that ran ahead takes
    // a skip; each used to keep its own offset to the other, and after a
    // stall the two disagreed by seconds -- each thought itself behind,
    // and neither held for the other.
    uint32_t skipped;
    uint32_t peer_time;     // the peer's time as it tells it
    sf::Clock peer_heard;   // since the peer last said anything
    // When this game last had a transfer armed on the external clock (our
    // time as the peer is told it; see GBLinkAnswerNotListening).
    bool listened;
    uint32_t listened_at;
    // The time of the last request this game answered, the peer's (see
    // GBSpacingReady); false once this game has clocked one itself since.
    bool prev_req_valid;
    uint32_t prev_req_time;
} gb_link;

// The spacing of transfers. On a cable the two consoles run on one clock,
// and a game's next transfer comes exactly as many cycles after the last
// one for both. A game answering on the external clock counts on that:
// Pokémon Crystal's serial interrupt re-arms the transfer at once with the
// byte it just sent still in SB, and its main loop puts the next byte
// there a little later, in the time the clocking game's own delay loop
// leaves it. Over a link the listening game ran on at its own pace, and
// on a busy machine the next request came in before it had loaded the
// byte: it sent the old one again and lost the byte it got (a nickname a
// letter short after a trade). So a request carries how long the clocking
// game ran since its last transfer, and the listening one takes it only
// once it has run as long since its own; that is never more than a
// couple of frames (kGBGapMax).
static constexpr uint32_t kGBGapUnit = 256; // half cycles, over IPC
static constexpr uint32_t kGBGapMax = 255 * kGBGapUnit;

struct {
    uint32_t time; // half machine cycles this game has run
    uint32_t last; // ... at its last transfer
} gb_spacing = {};

uint32_t GBSinceTransfer()
{
    return gb_spacing.time - gb_spacing.last;
}

void GBTransferDone()
{
    gb_spacing.last = gb_spacing.time;
}

void GBLinkReset()
{
    gb_link.seq = 0;
    gb_link.req_head = 0;
    gb_link.req_count = 0;
    gb_link.answered = false;
    gb_link.lockstep = false;
    gb_link.time = 0;
    gb_link.sent_time = 0;
    gb_link.pumped_time = 0;
    gb_link.time_credit = kGBTimesAtOnce;
    gb_link.active_until = 0;
    gb_link.peer_known = false;
    gb_link.rebase = false;
    gb_link.skipped = 0;
    gb_link.peer_time = 0;
    gb_link.listened = false;
    gb_link.listened_at = 0;
    gb_link.prev_req_valid = false;
    gb_link.prev_req_time = 0;
    GBTransferDone();
}

bool GBLinkHasRequest()
{
    return gb_link.req_count > 0;
}

const decltype(gb_link)::Request& GBLinkRequest()
{
    return gb_link.requests[gb_link.req_head];
}

void GBLinkPopRequest()
{
    gb_link.req_head = (gb_link.req_head + 1) % 16;
    gb_link.req_count--;
}

LinkStream& GBLinkSocket()
{
    return lanlink.server ? ls.tcpsocket[1] : lanlink.tcpsocket;
}

void GBLinkDropped()
{
    if (lanlink.server) {
        systemScreenMessage(_("Player 2 disconnected."));
        ls.tcpsocket[1].socket().disconnect();
    } else
        systemScreenMessage(_("Server disconnected."));
    RequestLinkClose();
}

void GBLinkSend(uint8_t kind, uint8_t seq, uint8_t data)
{
    const uint8_t frame[3] = { kind, seq, data };
    LinkSend(GBLinkSocket(), frame, sizeof(frame));
}

// Our time as the peer is told it.
uint32_t GBLinkNow()
{
    return gb_link.time - gb_link.skipped;
}

void GBLinkSendTime()
{
    const uint32_t t = GBLinkNow();
    const uint8_t frame[5] = { kGBFrameTime, (uint8_t)t, (uint8_t)(t >> 8),
                               (uint8_t)(t >> 16), (uint8_t)(t >> 24) };
    LinkSend(GBLinkSocket(), frame, sizeof(frame));
    gb_link.sent_time = gb_link.time;
}

// Whether the time may be told again already (see kGBTimesASecond). Where
// this side stops to wait it tells it all the same.
bool GBLinkTimeDue()
{
    gb_link.time_credit += gb_link.credit_clock.restart().asSeconds() * kGBTimesASecond;
    if (gb_link.time_credit > kGBTimesAtOnce)
        gb_link.time_credit = kGBTimesAtOnce;
    if (gb_link.time_credit < 1)
        return false;
    gb_link.time_credit -= 1;
    return true;
}

// How far our time is past the peer's (negative: behind).
int32_t GBLinkAhead()
{
    return (int32_t)(GBLinkNow() - gb_link.peer_time);
}

// Takes in every frame that has arrived: the peer's time, its request (for
// this game to answer when it listens), an answer to one of ours. False
// once the peer is gone or has stopped the link. The listening
// side runs this at every serial tick while it has a transfer armed --
// some 55 times a frame -- so it costs a non-blocking receive: it used to
// go through the selector with its minimal 1 ms wait, which Windows rounds
// up to its timer tick, and a waiting slave ran at a fraction of full speed
// (Pokémon Crystal's Cable Club check-in timed out on the master's side).
bool GBLinkPump()
{
    if (LinkIsClosing())
        return true;
    LinkStream& sock = GBLinkSocket();
    if (!sock.Pump()) {
        CableTrace("gb pump: connection lost, error %d", LastSocketError());
        return false;
    }
    bool time_seen = false;
    while (sock.Buffered() > 0) {
        const uint8_t* d = sock.Data();
        const uint8_t kind = d[0];
        if (kind < kGBFrameRequest || kind > kGBFrameTime
            || (!gb_link.lockstep && kind > kGBFrameBusy)) {
            // No frame: passed over, to where one begins.
            CableTrace("gb pump: bad frame %02x", kind);
            sock.Consume(1);
            continue;
        }
        const size_t len = kind == kGBFrameTime ? 5 : 3;
        if (sock.Buffered() < len)
            break;
        uint8_t f[5];
        memcpy(f, d, len);
        sock.Consume(len);
        gb_link.peer_heard.restart();
        switch (kind) {
        case kGBFrameTime:
            gb_link.peer_time = (uint32_t)f[1] | ((uint32_t)f[2] << 8)
                | ((uint32_t)f[3] << 16) | ((uint32_t)f[4] << 24);
            // Both clocks start with the session, so they are in step as
            // they are.
            gb_link.peer_known = true;
            time_seen = true;
            break;
        case kGBFrameRequest: {
            if (gb_link.req_count == 16)
                GBLinkPopRequest(); // the oldest, long given up
            auto& r = gb_link.requests[(gb_link.req_head + gb_link.req_count) % 16];
            gb_link.req_count++;
            r.seq = f[1];
            r.data = f[2];
            r.time = gb_link.peer_known ? gb_link.peer_time : GBLinkNow();
            gb_link.active_until = gb_link.time + kGBActiveSpan;
            break;
        }
        case kGBFrameReply:
        case kGBFrameBusy:
            gb_link.answered = true;
            gb_link.answer_kind = kind;
            gb_link.answer_seq = f[1];
            gb_link.answer_data = f[2];
            break;
        case kGBFrameGoodbye:
            CableTrace("gb pump: the peer stopped the link");
            return false;
        }
    }
    if (time_seen && gb_link.rebase) {
        // Back from a quiet spell, during which this side ran on: what it
        // ran past the peer is skipped (from the newest time the peer
        // told; an older one may have waited in the connection), and the
        // two are in step from here. A side that is behind takes nothing:
        // the one ahead waits for it, or skips in turn.
        const int32_t ahead = GBLinkAhead();
        if (ahead > 0)
            gb_link.skipped += (uint32_t)ahead;
        gb_link.rebase = false;
    }
    return true;
}

// The clocking side's transfer: send our byte and wait for its reply. False
// (the game gets 0xff) when none comes in time, or the peer is clocking too.
bool GBLinkExchange(uint8_t b, int timeout_ms, uint8_t* out)
{
    const uint8_t seq = ++gb_link.seq;
    gb_link.answered = false;
    gb_link.active_until = gb_link.time + kGBActiveSpan;
    if (gb_link.lockstep)
        GBLinkSendTime(); // the request's time
    GBLinkSend(kGBFrameRequest, seq, b);

    sf::Clock budget;
    for (;;) {
        if (LinkIsClosing())
            return false;
        if (!GBLinkPump()) {
            GBLinkDropped();
            return false;
        }
        if (gb_link.answered) {
            gb_link.answered = false;
            if (gb_link.answer_seq == seq) {
                if (gb_link.answer_kind != kGBFrameReply)
                    return false; // the peer was clocking too, or not listening
                *out = gb_link.answer_data;
                return true;
            }
            // An earlier exchange's, too late: not ours.
            CableTrace("gb exchange %u: late answer to %u dropped", seq, gb_link.answer_seq);
        }
        while (GBLinkHasRequest() && (lanlink.server || !gb_link.lockstep)) {
            // The peer clocked a transfer of its own while this game was
            // clocking: two clock masters on a cable shift in nothing from
            // each other. Over the lockstep the two games can clock in
            // exactly the same moments every time (Pokémon Crystal tries
            // every frame, both from the same point of the frame, and two
            // emulators started together stay in phase where two Game Boys
            // would drift apart), and neither would ever get through: the
            // server's transfer wins, and the client keeps it for its game
            // to answer when it next listens (GBLinkListen).
            GBLinkSend(kGBFrameBusy, GBLinkRequest().seq, 0xff);
            GBLinkPopRequest();
        }
        if (GBLinkSocket().suspended()) {
            // The connection dropped: the request goes again with the
            // resume, and the answer comes after it. Wait for it here --
            // the game is in the middle of the transfer -- for a while.
            sf::Clock waited;
            while (GBLinkSocket().suspended() && !LinkIsClosing()
                && waited.getElapsedTime().asMilliseconds() < kLinkResumeWaitMs) {
                LinkResumePoll();
                sf::sleep(sf::milliseconds(2));
            }
            if (GBLinkSocket().suspended())
                return false;
            budget.restart();
            continue;
        }
        const int left = timeout_ms - (int)budget.getElapsedTime().asMilliseconds();
        if (left <= 0) {
            CableTrace("gb exchange %u: no answer after %d ms", seq, timeout_ms);
            return false; // no listener: the transfer shifts in nothing
        }
        GBLinkSocket().Wait(left < 50 ? left : 50);
    }
}

// The listening side, at a serial tick with a transfer armed: answer the
// peer's request with our byte, if one has come.
bool GBLinkListen(uint8_t b, uint8_t* out)
{
    gb_link.active_until = gb_link.time + kGBActiveSpan;
    if (!GBLinkPump()) {
        GBLinkDropped();
        return false;
    }
    if (!GBLinkHasRequest())
        return false;
    const auto r = GBLinkRequest();
    if (gb_link.lockstep && gb_link.prev_req_valid) {
        // The spacing (see gb_spacing): the times of the peer's requests
        // tell how long it ran from the last one this game answered.
        int32_t gap = (int32_t)(r.time - gb_link.prev_req_time);
        if (gap > (int32_t)kGBGapMax)
            gap = (int32_t)kGBGapMax;
        if (gap > 0 && GBSinceTransfer() < (uint32_t)gap)
            return false;
    }
    GBLinkPopRequest();
    GBLinkSend(kGBFrameReply, r.seq, b);
    *out = r.data;
    gb_link.prev_req_time = r.time;
    gb_link.prev_req_valid = true;
    GBTransferDone();
    return true;
}

// The game arms a transfer on the external clock: a request already waiting
// is taken now. Pokémon Crystal's Cable Club desk arms one for a few dozen
// instructions a frame before it clocks one itself, and two games meet only
// where one's clock falls in the other's window, which the serial ticks, a
// byte's time apart, all but never saw. Two Game Boys drift into it; two
// games that came to the desk in the same frame (two emulators in step, the
// same moves) clocked in the same instants every frame and never met. Now
// the request one side keeps from such a collision (the server's, see
// GBLinkExchange) is taken in its next frame's window.
bool gbLinkListenNow(uint8_t b, uint8_t* out)
{
    if (gbLinkTimed())
        return false; // the adapter's clock, not another game's
    if (GetLinkMode() == LINK_GAMEBOY_IPC) {
        // The same over IPC, where the other side's request waits in its
        // outbox or was kept from a collision (gb_ipc_kept).
        const uint16_t r = gbLinkUpdateIPC(b, 1);
        if (!(r & 1))
            return false;
        *out = (uint8_t)(r >> 8);
        LinkObserveGB(LINK_OBSERVED_GB_RECEIVE, b, *out, true);
        return true;
    }
    if (GetLinkMode() != LINK_GAMEBOY_SOCKET || lanlink.numslaves != 1 || rollback_)
        return false;
    if (!GBLinkListen(b, out))
        return false;
    LinkObserveGB(LINK_OBSERVED_GB_RECEIVE, b, *out, true);
    return true;
}

// A request this game has not been listening for since it was made answers
// busy (see the lockstep). One made before this game last listened is
// not turned down while that was within the slack: the game is between
// two transfers, and takes it when it arms the next. Over a real round
// trip the listening side can be well past a request's time when it comes
// in, and it held for the lockstep in the few instructions an echoing
// game takes from one transfer's end to arming the next, where every
// request was turned down.
void GBLinkAnswerNotListening(bool listening)
{
    if (listening) {
        gb_link.listened = true;
        gb_link.listened_at = GBLinkNow();
        return;
    }
    while (GBLinkHasRequest()
           && (int32_t)(GBLinkNow() - GBLinkRequest().time) > kGBNotListening
           && !(gb_link.listened
                && (int32_t)(gb_link.listened_at - GBLinkRequest().time) >= 0
                && (int32_t)(GBLinkNow() - gb_link.listened_at) <= kGBNotListening)) {
        GBLinkSend(kGBFrameBusy, GBLinkRequest().seq, 0xff);
        GBLinkPopRequest();
    }
}

void gbLinkTick(int half_cycles, bool listening)
{
    gb_spacing.time += (uint32_t)half_cycles;
    if (!gb_link.lockstep || GetLinkMode() != LINK_GAMEBOY_SOCKET)
        return;
    gb_link.time += (uint32_t)half_cycles;
    if ((int32_t)(gb_link.time - gb_link.sent_time) >= kGBTimeQuantum
        && (int32_t)(gb_link.time - gb_link.pumped_time) >= kGBTimeQuantum) {
        if (GBLinkTimeDue())
            GBLinkSendTime();
        gb_link.pumped_time = gb_link.time;
        // And take in the peer's, so its time is never one that waited.
        if (!GBLinkPump()) {
            GBLinkDropped();
            return;
        }
    }
    GBLinkAnswerNotListening(listening);
    if (!gb_link.peer_known || GBLinkHasRequest())
        return; // a request: the peer waits for this game (see above)
    const int32_t window = (int32_t)(gb_link.active_until - gb_link.time) > 0
        ? kGBWindowActive : kGBWindowIdle;
    if (GBLinkAhead() <= window)
        return;
    if (gb_link.sent_time != gb_link.time)
        GBLinkSendTime(); // where we wait
    while (GBLinkAhead() > window) {
        if (LinkIsClosing() || GBLinkSocket().suspended())
            return; // the hold for the resume takes over
        if (!GBLinkPump()) {
            GBLinkDropped();
            return;
        }
        // A request from the peer, which waits for its answer and tells
        // no time meanwhile: run on, as when one is pending on entry, for
        // this game to answer it when it listens or to turn it down once
        // it has not (GBLinkAnswerNotListening, by this side's clock).
        // Held on, neither side moved until the peer counted as quiet --
        // a quarter of a second for every try at Pokémon Crystal's Cable
        // Club desk, where both games take turns to clock.
        if (GBLinkHasRequest())
            return;
        const int quiet = (int)gb_link.peer_heard.getElapsedTime().asMilliseconds();
        if (quiet >= kGBDryMs) {
            // The peer has stopped (paused, stalled): run on, and skip
            // what we ran past it once it speaks again.
            gb_link.rebase = true;
            return;
        }
        GBLinkSocket().Wait(kGBDryMs - quiet);
    }
}

// A slave's answer to a master's transfer start while this side's game has
// the port in General-Purpose mode: its SI/SO pins are GPIO then, outside
// the chain, and on a cable the master's transfer completes all the same
// and reads it as 0xffff. The two games switch modes at their own pace,
// and on two machines one is always first: GP mode handling dropped such a
// start (the drain discarded it, and a start the per-frame probe had taken
// was cleared by GP servicing), the master waited for a reply that never
// came and gave this side up as gone. Advance Wars between a Mac and a PC
// never got past its first transfer: the Mac's game was at its link screen
// while the PC's still had the port in GP mode at boot.
void SendNotTakingPart(LinkStream& sock)
{
    const uint8_t reply[4] = { 4, (uint8_t)(linkid << 2), 0xff, 0xff };
    LinkSend(sock, reply, sizeof(reply));
}

// The OS error left behind by the last failed socket call. The bundled SFML
// preserves it across its own err() logging, so this is reliable right after
// a Status::Error return.
int LastSocketError()
{
#if defined(_WIN32)
    return WSAGetLastError();
#else
    return errno;
#endif
}

const char* SocketErrorString(int error)
{
#if defined(_WIN32)
    char* const buf = socket_error_buf;
    if (FormatMessageA(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, NULL,
                       (DWORD)error, MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT), buf,
                       sizeof(buf), NULL) == 0) {
        snprintf(buf, sizeof(buf), "socket error %d", error);
    }
    return buf;
#else
    return strerror(error);
#endif
}

bool IsAddrInUse(int error)
{
#if defined(_WIN32)
    return error == WSAEADDRINUSE;
#else
    return error == EADDRINUSE;
#endif
}

bool IsAddrNotAvail(int error)
{
#if defined(_WIN32)
    return error == WSAEADDRNOTAVAIL;
#else
    return error == EADDRNOTAVAIL;
#endif
}

// How long one handshake poll waits for a player to connect: the modal
// connect dialog's poll can afford it, the per-frame poll of a reconnect
// cannot (sf::Time::Zero would wait forever, hence a microsecond).
sf::Time link_handshake_wait = sf::milliseconds(150);

// The connect handshake. The server sends each player, once it has accepted
// its connection, the banner below, with the player's number and how many
// players there are; the client answers with a hello (a marker, its
// protocol version and the rest zero), and once all are in the server sends
// a ready packet. A connection is resumable (see LinkStream) when both ends
// said so; the ready packet tells the client whether the server took its
// hello. Whoever leaves before the session starts, says something else or
// says nothing within kHelloMs is no player (every client that takes the
// banner says hello), and its place goes to the next that connects. A
// returning player (see the
// resume below) says hello with the session's id, its number and how much
// of the session it has received.
static constexpr uint32_t kLinkHelloMagic = link_banner::kHelloMagic;
static constexpr int kHelloMs = 5000;

uint64_t link_session_id = 0;
// The session's datagrams (see LinkDatagrams), and the address the server
// listens on, which they are bound to as well.
LinkDatagrams link_datagrams;
sf::IpAddress link_listen_address{0};
// VBAM_LINK_DATAGRAMS=0 in the environment: the connection alone, to compare.
static bool LinkDatagramsWanted()
{
    static const bool wanted = !getenv("VBAM_LINK_DATAGRAMS") || atoi(getenv("VBAM_LINK_DATAGRAMS")) != 0;
    return wanted;
}
bool client_buttons = false;          // client: the server's banner said "buttons"
bool link_server_resumable = false; // client: the server can resume
// Server: each player's place: free, connected and not said hello yet, or in
// (it can resume). From the ready packet on, -1 is one that cannot resume.
static constexpr int8_t kSeatFree = -2;
int8_t slave_hello[5] = { kSeatFree, kSeatFree, kSeatFree, kSeatFree, kSeatFree };
sf::Clock slave_hello_clock[5];

// The banner (internal/linkBanner.h): what the server links, from the link
// being connected (GetLinkMode() says none until it is).
uint8_t LinkBannerPortFor(LinkMode mode)
{
    switch (mode) {
    case LINK_RFU_SOCKET:
    case LINK_RFU_IPC:
        return link_banner::kWireless;
    case LINK_GAMEBOY_SOCKET:
    case LINK_GAMEBOY_IPC:
        return link_banner::kGameBoy;
    default:
        return link_banner::kCable;
    }
}

uint8_t LinkBannerPort()
{
    return LinkBannerPortFor(linkDriver ? linkDriver->mode : LINK_DISCONNECTED);
}

const char* LinkBannerPortName(uint8_t port)
{
    switch (port) {
    case link_banner::kCable:
        return N_("the GBA link cable");
    case link_banner::kWireless:
        return N_("the Wireless Adapter");
    case link_banner::kGameBoy:
        return N_("the Game Boy link cable");
    default:
        return N_("an unknown link");
    }
}

void WriteLinkBanner(sf::Packet& packet, uint16_t id)
{
    link_banner::Write(packet,
        OffersRollback() ? link_banner::kModeRollback : link_banner::kModeLink,
        LinkBannerPort(), id, lanlink.numslaves, link_session_id);
}

// Reads a banner; false, with why in message, if this client cannot link
// with the server that sent it. Both modes are taken: the client links in
// the server's.
bool ReadLinkBanner(sf::Packet& packet, link_banner::Banner& b, char* const message,
    size_t size)
{
    std::string name;
    packet >> name;
    if (!packet || name != link_banner::kName) {
        snprintf(message, size,
            N_("The link server runs an older version of VBA-M, which links differently. Both players need the same version."));
        return false;
    }
    packet >> b.version;
    if (packet && b.version != link_banner::kVersion) {
        packet >> b.mode >> b.port >> b.build;
        snprintf(message, size,
            N_("The link server (VBA-M %s) speaks version %u of the link protocol and this VBA-M (%s) version %u. Both players need the same version."),
            packet ? b.build.c_str() : "?", (unsigned)b.version, kVbamVersion.c_str(),
            (unsigned)link_banner::kVersion);
        return false;
    }
    packet >> b.mode >> b.port >> b.build >> b.id >> b.numslaves >> b.session;
    if (!packet) {
        snprintf(message, size, N_("Invalid link server response."));
        return false;
    }
    if (b.mode != link_banner::kModeLink && b.mode != link_banner::kModeButtons
        && b.mode != link_banner::kModeRollback) {
        snprintf(message, size, N_("The link server links in a mode this VBA-M does not know (%s)."),
            b.mode.c_str());
        return false;
    }
    if (b.port != LinkBannerPort()) {
        snprintf(message, size, N_("The link server uses %s and this VBA-M %s. Choose the same link type on both."),
            LinkBannerPortName(b.port), LinkBannerPortName(LinkBannerPort()));
        return false;
    }
    return true;
}

uint64_t NewLinkSessionId()
{
    uint64_t x = (uint64_t)std::chrono::high_resolution_clock::now().time_since_epoch().count();
    x ^= (uint64_t)(uintptr_t)&x;
#if !defined(__WXRETRO68__) && !defined(macintosh)
    std::random_device rd;
    x ^= ((uint64_t)rd() << 32) ^ (uint64_t)rd();
#endif
    // splitmix64
    x += 0x9e3779b97f4a7c15ULL;
    x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ULL;
    x = (x ^ (x >> 27)) * 0x94d049bb133111ebULL;
    x ^= x >> 31;
    return x ? x : 1;
}

// Start every connection attempt from a clean transfer state so a previous
// (possibly aborted, or dropped) session can't leak stale flags into the new
// one.
void ResetSocketSession()
{
    linkid = 0;
    link_close_pending = false;
    client_buttons = false;
    transfer_direction = 0;
    missed_recv_ms = 0;
    lc.transferring = false;
    ResetNormal();
    sock_session_live = false;
    sock_hold_released = false;
    sock_slave_lead = 0;
    sock_master_gp_frames = 0;
    sock_master_keepalives = 0;
    sock_master_quiet_ticks = 0;
    sock_master_streamed = false;
    rfu_client.transferring = false;
    rfu_client.unspent_frames = 0;
    rfu_server.ResetPacing();
    GpResetState();

    for (int i = 0; i < 4; i++) {
        cable_data[i] = 0xffff;
    }

    GBLinkReset();
    lanlink.connectedSlaves = 0;
    for (int8_t& h : slave_hello)
        h = kSeatFree;
}

// The client's connect to the server, non-blocking: ConnectUpdateSocket and
// ConnectUpdateRFUSocket poll it to completion. quiet leaves a synchronous
// failure unreported, for a reconnect that keeps trying.
ConnectionState StartSocketClientConnect(sf::TcpSocket& sock, bool quiet)
{
    lc.serverport = IP_LINK_PORT;

    sock.setBlocking(false);
    sf::Socket::Status status = sock.connect(lc.serveraddr, lc.serverport);

    connect_clock.restart();
    client_handshake_connected = false;
    // A synchronous failure (a refused connect, an unusable address)
    // latches for the poll loop's paced retry; NotReady means the
    // attempt is in flight and the poll's classification takes it from
    // there. Only a synchronous Error is fatal here.
    connect_attempt_failed = (status == sf::Socket::Status::Disconnected
        || status == sf::Socket::Status::Error);
    last_connect_attempt_ms = 0;

    if (status == sf::Socket::Status::Error) {
        if (!quiet)
            systemMessage(0, N_("Could not initiate connection to %s port %d: %s"),
                          lc.serveraddr.toString().c_str(), (int)lc.serverport,
                          SocketErrorString(LastSocketError()));
        return LINK_ERROR;
    }
    return LINK_NEEDS_UPDATE;
}

ConnectionState InitSocket()
{
    ResetSocketSession();
    link_reconnecting = false;
    link_handshake_wait = sf::milliseconds(150);
    link_session_id = lanlink.server ? NewLinkSessionId() : 0;
    link_server_resumable = false;

    if (lanlink.server) {
        // should probably use GetPublicAddress()
        //sid->ShowServerIP(sf::IpAddress::getLocalAddress());

        // too bad Listen() doesn't take an address as well
        // then again, old code used INADDR_ANY anyway
        sf::IpAddress bind_ip{0};

        if (IP_LINK_BIND_ADDRESS != "*") {
            auto resolved = sf::IpAddress::resolve(IP_LINK_BIND_ADDRESS);
            if (resolved) {
                bind_ip = resolved.value();
            } else {
                systemMessage(0,
                              N_("Could not resolve link server bind address \"%s\".\nUse \"*\" to listen on all interfaces."),
                              IP_LINK_BIND_ADDRESS.c_str());
                return LINK_ERROR;
            }
        }

        if (lanlink.tcplistener.listen(IP_LINK_PORT, bind_ip) == sf::Socket::Status::Error) {
            int error = LastSocketError();

            // A non-local bind address, typically the peer's IP typed into
            // the Server IP field: fall back to listening on all interfaces.
            if (IsAddrNotAvail(error) && bind_ip.toInteger() != 0) {
                systemMessage(0,
                              N_("Bind address \"%s\" is not a local address; listening on all interfaces instead."),
                              IP_LINK_BIND_ADDRESS.c_str());

                if (lanlink.tcplistener.listen(IP_LINK_PORT, sf::IpAddress{0}) != sf::Socket::Status::Error) {
                    link_listen_address = sf::IpAddress{0};
                    link_upnp::OnServerListening(IP_LINK_PORT, "*");
                    return LINK_NEEDS_UPDATE;
                }

                error = LastSocketError();
            }

            if (IsAddrInUse(error)) {
                systemMessage(0,
                              N_("Port %d is already in use by another program (or another emulator instance acting as server).\nClose it or change the link port."),
                              (int)IP_LINK_PORT);
            } else {
                systemMessage(0, N_("Failed to start link server on port %d: %s"),
                              (int)IP_LINK_PORT, SocketErrorString(error));
            }

            return LINK_ERROR;
        } else {
            link_listen_address = bind_ip;
            // Forward the port on the router, in the background.
            link_upnp::OnServerListening(IP_LINK_PORT, IP_LINK_BIND_ADDRESS);
            return LINK_NEEDS_UPDATE;
        }
    } else {
        // Non-blocking connect, polled to completion from the modal
        // progress dialog, which stays responsive and cancellable.
        return StartSocketClientConnect(lanlink.tcpsocket.socket(), false);
    }
}

// A socket client's connect, until it is established: true while it is
// still in flight (or being retried), false once it is up. Shared by the
// cable and Game Boy client and the wireless adapter's: a receive() on a
// connect still in flight fails (WSAENOTCONN on Windows), which read as the
// server dropping the client whenever the connect took longer than a
// loopback one, as it does across any real network.
bool ClientConnectPending(sf::TcpSocket& sock, char* const message, size_t size)
{
    if (client_handshake_connected)
        return false;
#if defined(_WIN32)
    // Classify the attempt with writability. A connect still in
    // flight is the only kind that is not writable, and it is the
    // only reliable signal on Windows: getpeername() reports
    // success for a connect in flight, and recv() fails with
    // WSAENOTCONN both while the SYN is being retransmitted and
    // after a refused connect, so neither can tell the states
    // apart. A connect whose port is not listening yet keeps
    // retransmitting its SYN and lands when the server comes up,
    // so an attempt in flight is simply left alone.
    //
    // Once resolved, a MSG_PEEK recv separates success -- data,
    // or WSAEWOULDBLOCK with none yet, and nothing consumed, so
    // the server's handshake packet stays intact for the receive
    // below -- from failure (WSAENOTCONN), which the paced retry
    // restarts.
    SOCKET handle = (SOCKET)sock.getNativeHandle();
    fd_set wset;
    FD_ZERO(&wset);
    FD_SET(handle, &wset);
    struct timeval tv0 = { 0, 0 };
    if (select(0, nullptr, &wset, nullptr, &tv0) > 0
            && FD_ISSET(handle, &wset)) {
        char probe;
        int pr = ::recv(handle, &probe, 1, MSG_PEEK);
        if (pr > 0
                || (pr == SOCKET_ERROR
                    && WSAGetLastError() == WSAEWOULDBLOCK)) {
            client_handshake_connected = true;
            LinkSetNoDelay(sock);
        } else {
            // Resolved and failed (or closed by the peer): latch
            // the failure so the paced retry restarts it.
            connect_attempt_failed = true;
        }
    }
#else
    // getpeername() succeeds only once the TCP connection is
    // ESTABLISHED -- the one platform where it is trustworthy;
    // the Windows branch above works around it reporting success
    // for a connect still in flight.
    if (sock.getRemoteAddress().has_value()) {
        client_handshake_connected = true;
        LinkSetNoDelay(sock);
    }
#if !defined(macintosh)
    else {
        // An attempt still in flight is not writable; one that is, and has
        // no peer, is over: refused, timed out, or connected and reset
        // since the last look.
        struct pollfd pf = {};
        pf.fd = sock.getNativeHandle();
        pf.events = POLLOUT;
        if (poll(&pf, 1, 0) > 0 && !sock.getRemoteAddress().has_value())
            connect_attempt_failed = true;
    }
#endif
#endif
    if (!client_handshake_connected) {
        // No deadline here: the user is watching a cancellable
        // progress dialog, so how long to keep trying is their
        // call, not a timer's.
        const int32_t elapsed = (int32_t)connect_clock.getElapsedTime().asMilliseconds();

        // A refused attempt (server not listening yet) reports
        // its error exactly once, on the next socket op
        // (ECONNREFUSED -> Error; later probes degrade to
        // ENOTCONN -> Disconnected, which also means "still
        // connecting" on macOS). Latch the failure and retry the
        // connect, throttled, so starting the client first works.
        // The other systems latch failures in the classification above
        // instead: Windows' recv() cannot tell a dead socket from one
        // whose connect is still in flight, and a receive on one that is
        // established just now takes the first byte of the server's
        // banner, after which neither side hears what it waits for.
#if defined(macintosh)
        char probe;
        size_t nr = 0;
        if (sock.receive(&probe, 1, nr) == sf::Socket::Status::Error)
            connect_attempt_failed = true;
#endif
        if (connect_attempt_failed && elapsed - last_connect_attempt_ms >= kConnectRetryMs) {
            last_connect_attempt_ms = elapsed;
            connect_attempt_failed = false;
            (void)sock.connect(lc.serveraddr, lc.serverport);
        }

        snprintf(message, size, N_("Connecting to server..."));
        return true;
    }
    return false;
}

// One poll of the server's handshake: takes a player in, and once all are
// in and have said hello (or are older clients), tells them all to start.
ConnectionState ServerHandshake(LinkStream* slaves, char* const message, size_t size)
{
    // Those connected: their hello, and whether they are still there. One
    // that is not a player used to keep its place, and the session started
    // without anyone in it.
    for (int i = 1; i <= lanlink.numslaves; i++) {
        if (slave_hello[i] == kSeatFree)
            continue;
        sf::TcpSocket& sock = slaves[i].socket();
        const char* gone = nullptr;
        if (slave_hello[i] > 0) {
            // In: it sends nothing until the session starts.
            if (!LinkSocketAlive(sock))
                gone = "left";
        } else {
            sock.setBlocking(false);
            sf::Packet hello;
            const sf::Socket::Status st = sock.receive(hello);
            if (st == sf::Socket::Status::Done) {
                uint32_t magic = 0, version = 0;
                uint64_t sid = 0, rx = 0;
                uint16_t id = 0;
                hello >> magic >> version >> sid >> id >> rx;
                if (hello && magic == kLinkHelloMagic && version == link_banner::kVersion)
                    slave_hello[i] = 1;
                else
                    gone = "said something else than hello";
            } else if (st == sf::Socket::Status::Disconnected || st == sf::Socket::Status::Error) {
                gone = "left without a hello";
            } else if (slave_hello_clock[i].getElapsedTime().asMilliseconds() >= kHelloMs) {
                gone = "said nothing";
            }
        }
        if (gone) {
            CableTrace("handshake: player %d %s: its place is free", i + 1, gone);
            sock.disconnect();
            slave_hello[i] = kSeatFree;
            lanlink.connectedSlaves--;
        }
    }

    if (lanlink.connectedSlaves < lanlink.numslaves) {
        sf::SocketSelector fdset;
        fdset.add(lanlink.tcplistener);

        if (fdset.wait(link_handshake_wait)) {
            // uint16_t to match the client's `packet >> receivedId`.
            uint16_t nextSlave = 1;
            while (slave_hello[nextSlave] != kSeatFree)
                nextSlave++;
            LinkStream& slave = slaves[nextSlave];

            sf::Socket::Status st = lanlink.tcplistener.accept(slave.socket());

            // Anything but a completed accept just means "no new client
            // this tick"; treating it as fatal (or counting a dead socket
            // as a connected slave) broke the whole session.
            if (st == sf::Socket::Status::Done) {
                LinkSetNoDelay(slave.socket());
                sf::Packet packet;
                WriteLinkBanner(packet, nextSlave);

                slave.socket().setBlocking(true);
                if (slave.socket().send(packet) == sf::Socket::Status::Done) {
                    snprintf(message, size, N_("Player %d connected"), nextSlave);
                    lanlink.connectedSlaves++;
                    slave_hello[nextSlave] = 0;
                    slave_hello_clock[nextSlave].restart();
                } else {
                    slave.socket().disconnect();
                }
            }
        }
        return LINK_NEEDS_UPDATE;
    }

    for (int i = 1; i <= lanlink.numslaves; i++)
        if (slave_hello[i] <= 0)
            return LINK_NEEDS_UPDATE;

    // In rollback mode the connection is the rollback link's, which does
    // not resume (yet).
    const bool rollback = OffersRollback();
    for (int i = 1; i <= lanlink.numslaves; i++) {
        // Ready, and whether this connection can resume: the server's call,
        // from the hello, so that the two ends agree.
        if (rollback)
            slave_hello[i] = -1;
        sf::Packet packet;
        packet << true << (slave_hello[i] > 0);
        slaves[i].socket().setBlocking(true);
        (void)slaves[i].socket().send(packet);
        slaves[i].Begin(slave_hello[i] > 0);
        // Its datagrams, at the link's port: it sends the first.
        if (LinkDatagramsWanted()) {
            if (!link_datagrams.open())
                (void)link_datagrams.Open(lanlink.tcplistener.getLocalPort(), link_listen_address);
            slaves[i].SetDatagrams(&link_datagrams, link_session_id, 0, (uint8_t)i);
        }
        CableTrace("handshake: player %d %s", i + 1,
            slave_hello[i] > 0 ? "can resume" : "cannot resume");
    }
    if (rollback) {
        std::vector<LinkStream*> streams;
        for (int i = 1; i <= lanlink.numslaves; i++)
            streams.push_back(&slaves[i]);
        BeginRollback(0, streams);
    }
    snprintf(message, size, N_("All players connected"));
    return LINK_OK;
}

// A client's datagrams, to the server's port, where its connection goes.
void ClientDatagrams()
{
    sf::TcpSocket& sock = lanlink.tcpsocket.socket();
    const nonstd::optional<sf::IpAddress> server = sock.getRemoteAddress();
    if (!server || !link_session_id || !LinkDatagramsWanted())
        return;
    link_datagrams.OpenUnbound();
    const sf::IpAddress address = *server;
    lanlink.tcpsocket.SetDatagrams(&link_datagrams, link_session_id, (uint8_t)linkid, 0, &address,
        sock.getRemotePort());
}

// One poll of a client's handshake.
ConnectionState ClientHandshake(char* const message, size_t size)
{
    sf::TcpSocket& sock = lanlink.tcpsocket.socket();
    if (ClientConnectPending(sock, message, size))
        return LINK_NEEDS_UPDATE;

    sf::Packet packet;
    sock.setBlocking(false);
    const sf::Socket::Status status = sock.receive(packet);

    if (status == sf::Socket::Status::Error || status == sf::Socket::Status::Disconnected) {
        snprintf(message, size, N_("Network error."));
        return LINK_ERROR;
    }
    if (status != sf::Socket::Status::Done)
        return LINK_NEEDS_UPDATE;

    if (linkid == 0) {
        link_banner::Banner banner;
        if (!ReadLinkBanner(packet, banner, message, size)) {
            sock.disconnect();
            return LINK_ERROR;
        }
        if (!IsValidClientTopology(banner.id, banner.numslaves)) {
            // Number 0: a session is running there. The hello says this is
            // a new player, not one of its players whose connection broke
            // again (LinkServerPollReturner()): if one of them is gone, the
            // session starts over and the next try gets the place.
            if (banner.id == 0) {
                sf::Packet hello;
                hello << kLinkHelloMagic << link_banner::kVersion << (uint64_t)0
                      << (uint16_t)0 << (uint64_t)0;
                sock.setBlocking(true);
                (void)sock.send(hello);
            }
            snprintf(message, size, N_("Invalid link server response."));
            sock.disconnect();
            return LINK_ERROR;
        }
        CableTrace("handshake: server VBA-M %s, link protocol %u, mode %s",
            banner.build.c_str(), (unsigned)banner.version, banner.mode.c_str());

        linkid = banner.id;
        lanlink.numslaves = banner.numslaves;

        // The ready packet says whether the server took the hello.
        link_server_resumable = true;
        link_session_id = banner.session;
        client_buttons = banner.mode == link_banner::kModeButtons;
        client_rollback = banner.mode == link_banner::kModeRollback;
        sf::Packet hello;
        hello << kLinkHelloMagic << link_banner::kVersion << (uint64_t)0
              << (uint16_t)0 << (uint64_t)0;
        // A button press server plays this player's game itself: the hello
        // says how this player takes the sound (linkButtons.cpp).
        if (client_buttons)
            LinkButtonsClientHello(hello);
        sock.setBlocking(true);
        const sf::Socket::Status st = sock.send(hello);
        sock.setBlocking(false);
        if (st != sf::Socket::Status::Done) {
            snprintf(message, size, N_("Network error."));
            return LINK_ERROR;
        }

        snprintf(message, size, N_("Connected as #%d, Waiting for %d players to join"),
            linkid + 1, lanlink.numslaves - linkid);
        return LINK_NEEDS_UPDATE;
    }

    bool gameReady = false, resumable = false;
    packet >> gameReady >> resumable;
    if (packet && gameReady && client_buttons) {
        // The game runs on the server from here on: this one shows it.
        link_server_resumable = false;
        sock.setBlocking(true);
        if (!LinkButtonsClientBegin(&sock, packet, message, size)) {
            sock.disconnect();
            return LINK_ERROR;
        }
        return LINK_OK;
    }
    if (packet && gameReady && client_rollback) {
        link_server_resumable = false;
        lanlink.tcpsocket.Begin(false);
        ClientDatagrams();
        BeginRollback(linkid, { &lanlink.tcpsocket });
        snprintf(message, size, N_("All players joined."));
        return LINK_OK;
    }
    if (packet && gameReady) {
        link_server_resumable = resumable;
        // The session runs non-blocking from here on (see LinkStream).
        lanlink.tcpsocket.Begin(link_server_resumable);
        ClientDatagrams();
        snprintf(message, size, N_("All players joined."));
        return LINK_OK;
    }
    return LINK_NEEDS_UPDATE;
}

ConnectionState ConnectUpdateSocket(char* const message, size_t size)
{
    const ConnectionState state = lanlink.server ? ServerHandshake(ls.tcpsocket, message, size)
                                                 : ClientHandshake(message, size);
    if (state == LINK_OK && linkDriver && linkDriver->mode == LINK_GAMEBOY_SOCKET)
        gb_link.lockstep = GBLinkSocket().resumable();
    return state;
}

void StartNormalSocket(uint8_t mode)
{
    if (!lanlink.numslaves)
        return;
    if (linktime < 0)
        linktime = 0;
    SendSocketKeepaliveOnce();
    sock_master_quiet_ticks = 0;
    const uint32_t word = g_linkGBA->CPUNormalWord((mode & link_normal::k32Bits) != 0);
    CableTrace("sock[%d] normal start data=%08x mode=%d start_time=%d", linkid, word, mode, linktime);
    uint8_t frame[kLinkNormalSize] = { kLinkNormalSize, kLinkNormalByte, mode, 0 };
    for (int i = 0; i < 4; i++) {
        frame[4 + i] = (uint8_t)((uint32_t)linktime >> (i * 8));
        frame[8 + i] = (uint8_t)(word >> (i * 8));
    }
    for (int i = 1; i <= lanlink.numslaves; i++) {
        for (int j = 1, at = 12; j <= lanlink.numslaves; j++) {
            if (j == i)
                continue;
            frame[at++] = (uint8_t)(cable_data[j] & 0xff);
            frame[at++] = (uint8_t)(cable_data[j] >> 8);
        }
        LinkSend(ls.tcpsocket[i], (const char*)frame, sizeof(frame));
    }
    linktime = 0;
}

// One keepalive ahead of the first transfer, so the slaves know from the start
// that this master sends them.
void SendSocketKeepaliveOnce()
{
    if (sock_master_streamed)
        return;
    sock_master_streamed = true;
    for (int i = 1; i <= lanlink.numslaves; i++)
        SendGpFrame(ls.tcpsocket[i], READ16LE(&LinkIoMem()[COMM_RCNT]));
}

// The slave's side of a normal mode transfer, told of by TakeNormal().
void UpdateNormalSocket()
{
    if (!normal_busy) {
        if (transfer_start_time_from_master - linktime > kMaxLinkClockLagTicks)
            linktime = transfer_start_time_from_master;
        if (linktime < transfer_start_time_from_master)
            return;
        // Past its time by a step of the CPU: from the next one's, or a long
        // run of them would come later and later. By more, it is this side's
        // lead, as for a multiplayer transfer.
        linktime -= transfer_start_time_from_master;
        if (linktime > kNormalCarryTicks) {
            sock_slave_lead = std::min(sock_slave_lead + linktime, (int)kMaxLinkClockAheadTicks);
            linktime = 0;
        }
        normal_busy = true;
    }
    if (linktime < link_normal::Ticks(normal_mode))
        return;
    NormalArrived();
    normal_pending = normal_busy = false;
    lc.transferring = false;
    missed_recv_ms = 0;
    sock_session_live = true;
    // The next may be in.
    cable_poll_ticks = 0;
    lc.CheckConn();
}

void StartCableSocket(uint16_t value)
{
    if (rollback_cable_) {
        rollback_cable_->Start(*g_linkGBA, value);
        return;
    }
    switch (GetSIOMode(value, READ16LE(&LinkIoMem()[COMM_RCNT]))) {
    case MULTIPLAYER: {
        if (!linkid && lanlink.numslaves == 0) {
        // No session peer: nothing is attached, so this is the bare
        // console. Registers take the stand-alone hardware masking, and
        // a lone master's Multi transfer never completes -- SD reads low
        // with no other unit driving it, so the start bit stays busy and
        // no serial IRQ fires (the suite's Multi timing tests
        // encode exactly this as their bare-hardware timeout).
        g_linkGBA->SioStandaloneSiocntWrite(value);
        break;
        }
        bool start = (value & 0x80) && !linkid && !transfer_direction;
        // clear start, seqno, si (RO on slave, start = pulse on master)
        value &= 0xff4b;
        // get current si.  This way, on slaves, it is low during xfer
        if (linkid) {
            if (!transfer_direction)
                value |= 4;
            else
                value |= READ16LE(&LinkIoMem()[COMM_SIOCNT]) & 4;
        }
        if (start) {
            // linktime overflows negative after ~128 s of emulated idle; a
            // negative published clock would still work (the slave's gate
            // passes trivially) but destroys the pacing semantics, so
            // normalize before publishing.
            if (linktime < 0)
                linktime = 0;
            SendSocketKeepaliveOnce();
            sock_master_quiet_ticks = 0;
            cable_data[0] = READ16LE(&LinkIoMem()[COMM_SIODATA8]);
            transfer_start_time_from_master = linktime;
            tspeed = value & 3;
            CableTrace("sock[%d] master start data=%04x speed=%d start_time=%d",
                linkid, cable_data[0], tspeed, transfer_start_time_from_master);
            (void)ls.Send();
            transfer_direction = RECEIVING;
            linktime = 0;
            UPDATE_REG(COMM_SIOMULTI0, cable_data[0]);
            UPDATE_REG(COMM_SIOMULTI1, 0xffff);
            WRITE32LE(&LinkIoMem()[COMM_SIOMULTI2], 0xffffffff);
            value &= ~0x40;
        }
        value |= (transfer_direction ? 1 : 0) << 7;
        value |= (linkid && !transfer_direction) ? 0x0c : 0x08; // set SD (high), SI (low on master)
        value |= linkid << 4; // set seq
        UPDATE_REG(COMM_SIOCNT, value);
        if (linkid)
            // SC low -> transfer in progress
            // not sure why SO is low
            UPDATE_REG(COMM_RCNT, transfer_direction ? 6 : 7);
        else
            // SI is always low on master
            // SO, SC always low during transfer
            // not sure why SO low otherwise
            UPDATE_REG(COMM_RCNT, transfer_direction ? 2 : 3);
        break;
    }
    case NORMAL8:
    case NORMAL32:
        if (StartsNormal(value))
            StartNormalSocket(link_normal::Mode(value));
        // The master's own side of the transfer is as without a cable: the
        // kSchedSio event ends it.
        g_linkGBA->SioStandaloneSiocntWrite(value);
        break;
    case UART:
    default:
        // No cable-driver transfer exists for this mode: behave as a
        // dangling cable (hardware-masked register commit).
        g_linkGBA->SioStandaloneSiocntWrite(value);
        break;
    }
}

// Drain any frames pending on one peer socket while we are in GP mode. GP
// state frames update the cache; a goodbye or dropped connection tears the
// session down (mirroring CableServer/CableClient::Recv); anything else is
// stale multiplayer traffic from before a mode switch -- parsed to its full
// length and discarded so the stream stays frame-aligned. peer_index is the
// peer's player id (server caches slave i at [i], the client caches the
// server at [0]). Returns false when the link is going down.
bool GpSocketDrainOne(LinkStream& sock, int peer_index)
{
    for (;;) {
        char buf[16];
        RecvResult r = ReceiveCableFrame(sock, buf, linkid != 0, 0, 50);
        if (r == RecvResult::Timeout || r == RecvResult::Suspended)
            return true; // nothing (whole) yet; drained again next poll
        if (r == RecvResult::Dropped || (uint8_t)buf[1] == kLinkGoodbyeByte) {
            if (linkid) {
                systemScreenMessage(_("Server disconnected."));
            } else {
                char message[30];
                snprintf(message, sizeof(message), _("Player %d disconnected."), peer_index + 1);
                systemScreenMessage(message);
                for (int j = 1; j <= lanlink.numslaves; j++) {
                    if (j != peer_index)
                        SendGoodbye(ls.tcpsocket[j]);
                    ls.tcpsocket[j].socket().disconnect();
                }
            }
            RequestLinkClose();
            return false;
        }
        if ((uint8_t)buf[1] == kLinkGpByte)
            gp_peer_rcnt[peer_index] = (uint16_t)((uint8_t)buf[2] | ((uint16_t)(uint8_t)buf[3] << 8));
        else if (linkid && (uint8_t)buf[0] != 4 && (uint8_t)buf[1] != kLinkNormalByte)
            SendNotTakingPart(sock); // a master's start: see there
        // else: a slave's late reply from before a mode switch; discarded
    }
}

// Per-tick GP servicing for the socket cable driver (local RCNT is in GP
// mode). 2-player-exact; the server does not relay slave<->slave GP state.
void GpSocketUpdate(int ticks)
{
    // GP mode has no multiplayer transfer in flight; clear the machinery so
    // a half-finished cycle from before the mode switch can't resume, and
    // never let GP quiescence accumulate toward the link-death timeout.
    transfer_direction = SENDING;
    lc.transferring = false;
    normal_pending = normal_busy = false;
    missed_recv_ms = 0;

    // State committed before the connection existed (or while the connect
    // dialog was still up) was never transmitted; publish it once.
    if (!gp_socket_sent_initial) {
        gp_socket_sent_initial = true;
        GpSocketRcntWritten(READ16LE(&LinkIoMem()[COMM_RCNT]));
    }

    // Throttle the receive poll: LinkUpdate runs every instruction batch,
    // and even a minimal selector wait per call would swamp the emulator.
    gp_poll_ticks += ticks;
    if (gp_poll_ticks >= (int)(TICKS_PER_FRAME / 4)) {
        gp_poll_ticks = 0;
        if (linkid) {
            if (!GpSocketDrainOne(lanlink.tcpsocket, 0))
                return;
        } else {
            for (int i = 1; i <= lanlink.numslaves; i++)
                if (!GpSocketDrainOne(ls.tcpsocket[i], i))
                    return;
        }
    }

    GpCommitMerged(GpMergeInputs(READ16LE(&LinkIoMem()[COMM_RCNT]),
                                 linkid ? gp_peer_rcnt : gp_peer_rcnt + 1,
                                 linkid ? 1 : lanlink.numslaves));
}

// Socket-mode flavor of the ahead-throttle nap for the lan cable client --
// the network counterpart of the IPC transfer-start doorbell. Two
// differences from the blind LinkAheadThrottleStep. (1) The nap waits on
// the client's own socket, so the master's next transfer interrupts it
// immediately (over sockets the transfer data itself is the bell; there is
// no shared memory to ring through); on wake the caller polls at once
// instead of waiting out the emulated-tick poll cadence, which a blind nap
// starved to one look every ~70 quanta of wall time. (2) The caller tracks
// consecutive dry quanta: several in a row mean there is no live transfer
// stream to pace against (idle map screen, boot), so the hold is released
// instead of burning the whole nap budget against dead air -- the failure
// that froze a lan client for ~10 s after connecting (advancing ~64 ticks
// per 1 ms nap) and then let it race unthrottled once the budget died,
// while the server ran full speed.
bool LinkAheadThrottleStepSocket(bool* woke_by_data)
{
    *woke_by_data = false;
    if (ahead_throttle_budget_us <= 0)
        return false;
    ahead_throttle_budget_us -= 1000;
    *woke_by_data = lc.WaitData(1);
    return true;
}

void UpdateCableSocket(int ticks)
{
    if (rollback_cable_) {
        rollback_cable_->Update(*g_linkGBA, ticks);
        return;
    }
    if ((READ16LE(&LinkIoMem()[COMM_RCNT]) >> 14) == 2) {
        GpSocketUpdate(ticks);
        return;
    }

    // Master between transfers: the keepalive (see kSockKeepaliveTicks).
    if (!linkid && sock_master_streamed && transfer_direction != RECEIVING) {
        sock_master_quiet_ticks += ticks;
        if (sock_master_quiet_ticks >= kSockKeepaliveTicks) {
            sock_master_quiet_ticks = 0;
            for (int i = 1; i <= lanlink.numslaves; i++)
                SendGpFrame(ls.tcpsocket[i], READ16LE(&LinkIoMem()[COMM_RCNT]));
        }
    }

    if (linkid && transfer_direction == SENDING) {
        // linktime overflows negative after ~128 s of emulated time without
        // a transfer; a negative clock deadlocks the send gate below until
        // it wraps back positive (~128 s later). Pokémon reaches the Cable
        // Club minutes into a session, so this window is hit in normal
        // play, not just in pathological cases.
        if (linktime < 0) {
            CableTrace("sock[%d] idle-overflow clamp (linktime<0)", linkid);
            linktime = 0;
        }

        // Between transfers, poll for the master's next start frame here
        // rather than only in the frontend's once-per-frame
        // CheckLinkConnection: a master chaining several transfers per
        // frame off its timer interrupt (Pokémon clocks its whole command
        // block back-to-back) outruns a 60 Hz poll unrecoverably.
        if (!lc.transferring) {
            cable_poll_ticks += ticks;
            // Only poll for the master's next start frame while a session
            // is actually live (sock_session_live is set once a transfer
            // has completed). An idle client -- a game that never opens
            // the link -- would otherwise pay 64 selector waits a frame
            // forever, and Windows' select() costs about a millisecond
            // per call: the client crawled at ~15 fps against an idle
            // server while the same game ran free on the server side.
            // The per-frame CheckLinkConnection probe still notices the
            // master's first start frame within a frame.
            if (cable_poll_ticks >= (int)(TICKS_PER_FRAME / 64)
                && sock_session_live) {
                cable_poll_ticks = 0;
                lc.CheckConn();
            }
            if (!lc.transferring) {
                // Between transfers, hold a slave that ran several frames
                // ahead of the master's transfer stream (see
                // kMaxLinkClockAheadTicks). The hold naps on the socket so
                // the master's next start wakes us instantly (see
                // LinkAheadThrottleStepSocket).
                // Hard pacing, socket flavor: once a session is live, a
                // client more than the clock-ahead cap past the master's
                // stream BLOCKS on its socket -- zero emulation -- until the
                // master's next transfer arrives. A sleep-and-continue nap
                // creeps (~64 ticks per quantum), and against a paused
                // master the creep walks the game into its quiet-vblank
                // desync; blocking holds the client frozen (the synched
                // pause) and doubles as the turbo lock. Escapes: data from
                // the master (the socket is the doorbell), link teardown or
                // mode exit, or a dead connection noticed by the periodic
                // CheckConn.
                // Only while this side's game is still servicing the link
                // (serial IRQ enabled): a game that closed it -- Pokémon
                // after a battle -- has nothing to keep in step with.
                // And only while the master is streaming: a running game
                // can go quiet with the link open (Pokémon back in the
                // Cable Club room waits on its partner without transfers),
                // and holding the slave then deadlocks both. The master's
                // keepalive tells the two apart: it comes only from a
                // master that is running without transfers, every
                // kSockKeepaliveTicks of its time, and each lets this side
                // run as far; a master that sends nothing at all is
                // stalled, and the slave stays frozen with it. (Each used
                // to let it go until the master's next transfer: over a
                // real round trip, where the master waits out every
                // transfer and the slave does not, the slave's game ran
                // many frames to each of the master's between them, and
                // Final Fantasy Tactics Advance's Team Up gave up on the
                // master.) Against a master too old to send keepalives the
                // hold lets go after kSockHoldDryMs of silence instead, as
                // it cannot tell.
                if ((int64_t)linktime + sock_slave_lead > kMaxLinkClockAheadTicks
                        + (int64_t)sock_master_keepalives * kSockKeepaliveTicks
                    && sock_session_live && !sock_hold_released
                    && (READ16LE(&LinkIoMem()[COMM_SIOCNT]) & 0x4000)) {
                    int dry = 0;
                    sf::Clock quiet;
                    while (!LinkIsClosing() && !lc.transferring
                           && GetLinkMode() == LINK_CABLE_SOCKET) {
                        // Held through a resume, too: let go, this side
                        // ran on for as long as it took.
                        if (lanlink.tcpsocket.suspended()) {
                            if (!LinkWaitForResume())
                                break;
                            quiet.restart();
                            continue;
                        }
                        bool woke_by_data = false;
                        if (!LinkAheadThrottleStepSocket(&woke_by_data))
                            break;
                        ahead_throttle_budget_us += 1000;
                        if (woke_by_data) {
                            const unsigned gp_before = sock_master_gp_frames;
                            cable_poll_ticks = 0;
                            lc.CheckConn();
                            dry = 0;
                            quiet.restart();
                            if (!lc.transferring
                                && sock_master_gp_frames != gp_before)
                                break; // a keepalive: run its time
                        } else if (sock_master_gp_frames == 0
                                   && quiet.getElapsedTime().asMilliseconds()
                                       >= kSockHoldDryMs) {
                            sock_hold_released = true;
                            break;
                        } else if ((++dry & 511) == 0) {
                            lc.CheckConn();
                        }
                    }
                }
                if (!lc.transferring)
                    return;
                sock_session_live = true;
            }
            ahead_throttle_budget_us = kAheadThrottleBudgetUs;
        }
    }

    if (linkid && transfer_direction == SENDING && normal_pending) {
        UpdateNormalSocket();
        return;
    }

    if (linkid && transfer_direction == SENDING && lc.transferring) {
        // Pace our reply to the master's inter-transfer gap, but never
        // wait out a clock desync bigger than the cap: past it the master
        // is only serving dead air waiting for our reply.
        // The whole gap, always: the game loads its reply some time into
        // it, as late as two thirds of the way (Advance Wars), and a reply
        // taken sooner is the word before. The lead kept below is never
        // made up by answering early.
        if (transfer_start_time_from_master - linktime > kMaxLinkClockLagTicks)
            linktime = transfer_start_time_from_master;
        if (linktime < transfer_start_time_from_master)
            return;
        cable_absent = !InMultiplayerMode();
        cable_data[linkid] = cable_absent ? 0xffff : READ16LE(&LinkIoMem()[COMM_SIODATA8]);

        CableTrace("sock[%d] slave latch data=%04x linktime=%d start_time=%d",
            linkid, cable_data[linkid], linktime, transfer_start_time_from_master);
        (void)lc.Send();
        if (!cable_absent) {
            UPDATE_REG(COMM_SIODATA32_L, cable_data[0]);
            UPDATE_REG(COMM_SIOCNT, READ16LE(&LinkIoMem()[COMM_SIOCNT]) | 0x80);
        }
        transfer_direction = RECEIVING;
        // What this side ran past the master's gap is its lead on the
        // master, and it is kept: the ahead hold above goes by the lead
        // over the whole stream, not since the last transfer. This used to
        // start over from 0 at every transfer, so a slave could run the
        // whole cap ahead again between each two: with a round trip of
        // latency, during which the master waits for every word, that was
        // three frames a transfer, and Pokémon's block exchange, some
        // twenty transfers a frame, put the slave's game a block ahead of
        // the master's (each sent its block while the other sent zeros).
        // It is kept apart from linktime, which counts this transfer's
        // time from 0 (the 2-player completion below). A slave at the cap
        // is held after every transfer until the master's next start, and
        // then runs the master's gap and answers: the gaps its game sees
        // are the master's.
        sock_slave_lead += linktime - transfer_start_time_from_master;
        if (sock_slave_lead < 0)
            sock_slave_lead = 0;
        if (sock_slave_lead > kMaxLinkClockAheadTicks)
            sock_slave_lead = kMaxLinkClockAheadTicks;
        linktime = 0;
    }

    if (linkid && lanlink.numslaves == 1 && transfer_direction == RECEIVING
        && linktime >= trtimeend[0][tspeed]) {
        // 2-player slave: nothing more travels on the wire for this
        // transfer -- SIOMULTI0 was committed at send time from the
        // master's start frame and SIOMULTI1 is our own word -- so complete
        // at the hardware transfer time and go idle. The old code parked in
        // Recv() until the *next* start frame arrived, which delayed the
        // last serial IRQ of every burst by a whole frame and turned any
        // master-side lull into 50 ms emulation stalls that accumulated
        // missed_recv_ms into a bogus "Link timeout." The next start frame
        // is picked up by the tick-throttled poll above. 3-4 player
        // sessions keep the pipelined path below: the other slaves' words
        // genuinely travel in the master's next frame.
        if (!cable_absent) {
            if (READ16LE(&LinkIoMem()[COMM_SIOCNT]) & 0x4000)
                g_linkGBA->CPURaiseSioIRQ();

            UPDATE_REG(COMM_SIOCNT, (READ16LE(&LinkIoMem()[COMM_SIOCNT]) & 0xff0f) | (linkid << 4));
            UPDATE_REG(COMM_SIOMULTI1, cable_data[1]);
            // Absent slots read back 0xffff on hardware.
            UPDATE_REG(COMM_SIOMULTI2, 0xffff);
            UPDATE_REG(COMM_SIOMULTI3, 0xffff);
        }
        transfer_direction = SENDING;
        linktime -= trtimeend[0][tspeed];

        lc.transferring = false;
        missed_recv_ms = 0;
        // The session is live from the first completed transfer on. This
        // used to be set only where the idle poll above itself detected a
        // start -- and that poll, like the ahead hold, runs only once the
        // session is live, so a slave that learned of every transfer from
        // the frontend's throttled per-frame probe never got either: one
        // transfer per probe (four frames), and no pacing at all.
        sock_session_live = true;
        CableTrace("sock[%d] commit M0=%04x M1=%04x M2=ffff M3=ffff irq=%d",
            linkid, READ16LE(&LinkIoMem()[COMM_SIOMULTI0]), cable_data[1],
            (READ16LE(&LinkIoMem()[COMM_SIOCNT]) & 0x4000) ? 1 : 0);
        LinkObserveCommit();
        return;
    }

    if (transfer_direction == RECEIVING && linktime >= trtimeend[lanlink.numslaves - 1][tspeed]) {
        // Commit the transfer (IRQ, SIOCNT, SIOMULTI) only when the peer
        // frames actually arrived. The old code committed unconditionally,
        // publishing the *previous* transfer's cable_data as this one's
        // result on any 50 ms hiccup -- a silent, undetectable desync.
        // On a miss, stay in RECEIVING and retry next update, forever: a
        // real cable never times out, and a stalled peer (occluded or
        // dragged window, coalesced timers, an Android app backgrounded)
        // only freezes progress -- the stream is still frame-aligned when
        // it comes back. A peer that actually DIED is caught by the TCP
        // layer instead (goodbye frame or Dropped status in
        // Recv/CheckSendResult), so no wall-clock budget is needed on any
        // platform.
        bool received;
        if (linkid) {
            lc.transferring = true;
            received = lc.Recv();
        } else {
            received = ls.Recv(); // Receive data from all of the slaves
        }
        if (!received && AnyLinkStreamSuspended() && LinkWaitForResume())
            received = linkid ? lc.Recv() : ls.Recv();

        if (!received) {
            if (LinkIsClosing())
                return; // drop already flagged; CloseLink runs after update
            missed_recv_ms += 50;
            CableTrace("sock[%d] recv miss (missed_recv_ms=%d)", linkid,
                missed_recv_ms);
            return;
        }
        missed_recv_ms = 0;

        if (!linkid || !cable_absent) {
            if (READ16LE(&LinkIoMem()[COMM_SIOCNT]) & 0x4000)
                g_linkGBA->CPURaiseSioIRQ();

            UPDATE_REG(COMM_SIOCNT, (READ16LE(&LinkIoMem()[COMM_SIOCNT]) & 0xff0f) | (linkid << 4));
            UPDATE_REG(COMM_SIOMULTI1, cable_data[1]);
            UPDATE_REG(COMM_SIOMULTI2, cable_data[2]);
            UPDATE_REG(COMM_SIOMULTI3, cable_data[3]);
        }
        transfer_direction = SENDING;
        linktime -= trtimeend[lanlink.numslaves - 1][tspeed];

        CableTrace("sock[%d] commit M0=%04x M1=%04x M2=%04x M3=%04x irq=%d",
            linkid, READ16LE(&LinkIoMem()[COMM_SIOMULTI0]), cable_data[1],
            cable_data[2], cable_data[3],
            (READ16LE(&LinkIoMem()[COMM_SIOCNT]) & 0x4000) ? 1 : 0);
        LinkObserveCommit();
    }
}

LinkStream& LinkSlaveStream(int i)
{
    return linkDriver && linkDriver->mode == LINK_RFU_SOCKET
        ? rfu_server.tcpsocket[i] : ls.tcpsocket[i];
}

// The session's streams, suspended or resumed, as the players were last told
// (LinkResumeMessages).
bool link_resuming = false;

// How long closing a connection waits for the peer to take the goodbye.
static constexpr int kGoodbyeLingerMs = 250;

// Tells the peers the session is over, in its own terms: the cable's goodbye
// frame, an empty packet for the wireless adapter's (every packet of a
// session has data), the Game Boy's goodbye frame for a peer that knows it
// (one that does not, an older build, sees the connection close), and lets
// the connections go. A drop is resumed now, so the end of a session has to
// be said.
void CloseSessionStreams()
{
    const LinkMode mode = linkDriver ? linkDriver->mode : LINK_DISCONNECTED;
    auto goodbye = [this, mode](LinkStream& sock) {
        if (!sock.active() || sock.suspended() || sock.dropped())
            return;
        if (mode == LINK_GAMEBOY_SOCKET) {
            if (sock.resumable()) {
                const uint8_t frame[3] = { kGBFrameGoodbye, 0, 0 };
                (void)sock.Send(frame, sizeof(frame));
            }
        } else if (mode == LINK_RFU_SOCKET) {
            (void)sock.SendPacket(sf::Packet());
        } else {
            SendGoodbye(sock);
        }
    };

    if (lanlink.server) {
        for (int i = 1; i <= lanlink.numslaves; i++)
            goodbye(LinkSlaveStream(i));
    } else {
        goodbye(lanlink.tcpsocket);
    }
    auto datagrams = [this](const char* who, int n, const LinkStream& stream) {
        if (stream.active() && (stream.datagrams_sent() || stream.datagram_bytes()))
            CableTrace("datagrams with %s %d: %llu sent, %llu of %llu bytes came by one first, %llu ahead of their turn", who, n,
                (unsigned long long)stream.datagrams_sent(), (unsigned long long)stream.datagram_bytes(),
                (unsigned long long)stream.rx_total(), (unsigned long long)stream.datagram_gaps());
    };
    datagrams("player", 1, lanlink.tcpsocket);
    for (int i = 1; i <= 3; i++)
        datagrams("player", i + 1, ls.tcpsocket[i]);
    for (int i = 1; i <= 4; i++)
        datagrams("player", i + 1, rfu_server.tcpsocket[i]);
    lanlink.tcpsocket.Close(kGoodbyeLingerMs);
    for (int i = 1; i <= 3; i++)
        ls.tcpsocket[i].Close(kGoodbyeLingerMs);
    for (int i = 1; i <= 4; i++)
        rfu_server.tcpsocket[i].Close(kGoodbyeLingerMs);
}

void CloseSocket()
{
    CloseSessionStreams();
    CloseResume();
    link_resuming = false;

    // Free the listening port. It used to leak: the listener kept the link
    // port bound for the whole process lifetime.
    lanlink.tcplistener.close();
    link_datagrams.Close();
    link_upnp::OnServerClosed();
    lanlink.connectedSlaves = 0;
    GpResetState();
}

// Reconnecting a dropped network session.
//
// A dropped connection used to close the link, and the players had to start
// it again by hand on both sides. Now the session stays open, two ways:
//
// Resuming (both ends of the connection on the resumable protocol, see
// LinkStream). The connection's stream is suspended, the emulation is held
// (IsLinkResuming: the frontends stop running frames, as when paused), and
// the client connects to the server again and says hello with the session's
// id, its number and how much of the session it has received; the server
// answers with how much it has, and both send what the other missed. The
// games never see the drop. The server takes the returning player at its
// listening port at any time: it may not have noticed the drop (nothing it
// sent failed). If the session cannot be resumed (the server was restarted,
// a player's emulator was, the bytes missed are gone), the link starts
// over as below.
//
// Starting over (older peers, or a session that cannot be resumed). The
// client connects to the server again, paced like the first connect, and
// the server keeps listening and takes its players back through the same
// handshake as at the start. The games run unlinked meanwhile, as with the
// cable pulled out, and see the link come back.
//
// Either goes on until the link is closed (Stop Link, another ROM,
// quitting).

// Paces a client's new handshake after one failed.
sf::Clock reconnect_clock;
bool reconnect_restart_pending = false;

void BeginLinkReconnect()
{
    const bool server = lanlink.server;

    CloseResume();
    link_resuming = false;
    // Every player goes back through the handshake, so the ones still
    // connected are let go too (with the goodbye, so they do not try to
    // resume): they reconnect at once.
    CloseSessionStreams();
    if (server) {
        link_session_id = NewLinkSessionId();
    } else {
        link_session_id = 0;
        link_server_resumable = false;
    }

    ResetSocketSession();
    GpResetState();
    link_reconnecting = true;
    link_handshake_wait = sf::microseconds(1);
    gba_connection_state = LINK_NEEDS_UPDATE;

    if (server) {
        systemScreenMessage(_("Link lost; waiting for the players to reconnect..."));
    } else {
        systemScreenMessage(_("Link lost; reconnecting to the server..."));
        reconnect_restart_pending =
            StartSocketClientConnect(lanlink.tcpsocket.socket(), true) == LINK_ERROR;
        reconnect_clock.restart();
    }
    CableTrace("reconnect: link lost (%s)", server ? "server" : "client");
}

// One poll of the reconnect, from CheckLinkConnection (once a frame).
void LinkReconnectStep()
{
    if (reconnect_restart_pending) {
        if (reconnect_clock.getElapsedTime().asMilliseconds() < kConnectRetryMs)
            return;
        reconnect_clock.restart();
        lanlink.tcpsocket.Close();
        ResetSocketSession();
        reconnect_restart_pending =
            StartSocketClientConnect(lanlink.tcpsocket.socket(), true) == LINK_ERROR;
        if (reconnect_restart_pending)
            return;
    }

    char message[128] = "";
    const ConnectionState state = (this->*linkDriver->connectUpdate)(message, sizeof(message));
    if (message[0]) {
        char* const last = reconnect_last_message;
        if (strcmp(last, message) != 0) {
            snprintf(last, sizeof(reconnect_last_message), "%s", message);
            CableTrace("reconnect: %s", message);
        }
    }
    if (state == LINK_OK) {
        link_reconnecting = false;
        link_handshake_wait = sf::milliseconds(150);
        gba_connection_state = LINK_OK;
        systemScreenMessage(lanlink.server ? _("All players reconnected.")
                                           : _("Reconnected to the server."));
    } else if (state != LINK_NEEDS_UPDATE) {
        // The server let us go mid-handshake (it was still noticing the
        // drop, or it is full): start over, paced.
        CableTrace("reconnect: handshake failed, starting over");
        gba_connection_state = LINK_NEEDS_UPDATE;
        reconnect_restart_pending = true;
        reconnect_clock.restart();
    }
}

// Whether a player's connection is still up, as far as can be told without
// reading from it: a peer that closed or reset it has left something to
// read that says so.
bool LinkSocketAlive(sf::TcpSocket& sock)
{
#if defined(macintosh)
    (void)sock;
    return true; // the MacTCP layer cannot peek
#else
    const auto handle = sock.getNativeHandle();
    char probe;
#if defined(_WIN32)
    fd_set rset;
    FD_ZERO(&rset);
    FD_SET(handle, &rset);
    struct timeval tv0 = { 0, 0 };
    if (select(0, &rset, nullptr, nullptr, &tv0) <= 0)
        return true; // nothing to read
    return ::recv(handle, &probe, 1, MSG_PEEK) > 0;
#else
    const ssize_t n = ::recv(handle, &probe, 1, MSG_PEEK | MSG_DONTWAIT);
    if (n < 0)
        return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR;
    return n > 0;
#endif
#endif
}

// The session's streams that are suspended, waiting to be resumed.
bool AnyLinkStreamSuspended()
{
    if (!linkDriver || !LinkModeReconnects(linkDriver->mode) || IsLinkReconnecting())
        return false;
    if (!lanlink.server)
        return lanlink.tcpsocket.suspended();
    for (int i = 1; i <= lanlink.numslaves; i++)
        if (LinkSlaveStream(i).suspended())
            return true;
    return false;
}

bool IsLinkResuming()
{
    // A button press server whose player is gone: both games wait for it.
    if (!buttons_host && LinkButtonsServerEnabled() && LinkButtonsServerWaiting())
        return true;
    return AnyLinkStreamSuspended();
}

// A transfer the connection dropped in the middle of waits here for it to be
// resumed. Were the game let run on, the transfer would end late by as long
// as the resume took -- the frontends hold only between frames -- and
// Pokémon Emerald takes a frame without its transfers for a broken link.
// True when the connections are back.
bool LinkWaitForResume()
{
    sf::Clock waited;
    while (AnyLinkStreamSuspended() && !LinkIsClosing()
        && waited.getElapsedTime().asMilliseconds() < kLinkResumeWaitMs) {
        LinkResumePoll();
        sf::sleep(sf::milliseconds(2));
    }
    return !AnyLinkStreamSuspended() && !LinkIsClosing();
}

// A resume that cannot be: start the session over (see above).
void LinkStartOver(const char* why)
{
    CableTrace("resume: %s; starting over", why);
    // Deferred: this may run in the middle of a transfer, which bails out
    // (LinkIsClosing); CheckLinkConnection starts the session over.
    RequestLinkClose();
}

// How long one step of a resume handshake may take.
static constexpr int kResumeStepMs = 5000;
// How long the emulation is held for a resume. A peer that has not come back
// by then may never (its emulator was closed): the session starts over, and
// the games run on unlinked until the players are back.
static constexpr int kResumeGiveUpMs = 60000;
sf::Clock resume_clock;

// The client's resume.
struct {
    int state = 0; // 0 connect (paced), 1 connecting, 2 hello sent, 3 waiting for the answer
    bool started = false;
    sf::TcpSocket sock;
    sf::Clock clock;
} client_resume;

// The server's newcomer: a connection taken while the session runs, which
// may be a player returning.
struct {
    bool pending = false;
    sf::TcpSocket sock;
    sf::Clock clock;
} returner;

void CloseResume()
{
    client_resume.sock.disconnect();
    client_resume.state = 0;
    client_resume.started = false;
    returner.sock.disconnect();
    returner.pending = false;
}

void LinkClientResumeStep()
{
    LinkStream& stream = lanlink.tcpsocket;
    switch (client_resume.state) {
    case 0: {
        if (client_resume.started
            && client_resume.clock.getElapsedTime().asMilliseconds() < kConnectRetryMs)
            return;
        client_resume.started = true;
        client_resume.clock.restart();
        client_resume.sock.disconnect();
        if (StartSocketClientConnect(client_resume.sock, true) == LINK_ERROR)
            return; // tried again, paced
        client_resume.state = 1;
        return;
    }
    case 1: {
        char message[128];
        if (ClientConnectPending(client_resume.sock, message, sizeof(message)))
            return;
        client_resume.state = 2;
        client_resume.clock.restart();
        return;
    }
    case 2:
    case 3: {
        sf::Packet packet;
        const sf::Socket::Status st = client_resume.sock.receive(packet);
        if (st == sf::Socket::Status::Disconnected || st == sf::Socket::Status::Error
            || (st != sf::Socket::Status::Done
                && client_resume.clock.getElapsedTime().asMilliseconds() >= kResumeStepMs)) {
            // Try again, paced.
            client_resume.sock.disconnect();
            client_resume.state = 0;
            client_resume.clock.restart();
            return;
        }
        if (st != sf::Socket::Status::Done)
            return;
        if (client_resume.state == 2) {
            // The server's banner: the session must be the same one.
            link_banner::Banner banner;
            char why[256];
            if (!ReadLinkBanner(packet, banner, why, sizeof(why))
                || banner.session != link_session_id) {
                client_resume.sock.disconnect();
                client_resume.state = 0;
                LinkStartOver("the server has another session");
                return;
            }
            sf::Packet hello;
            hello << kLinkHelloMagic << link_banner::kVersion << link_session_id
                  << (uint16_t)linkid << stream.rx_total();
            client_resume.sock.setBlocking(true);
            const sf::Socket::Status sent = client_resume.sock.send(hello);
            client_resume.sock.setBlocking(false);
            if (sent != sf::Socket::Status::Done) {
                client_resume.sock.disconnect();
                client_resume.state = 0;
                return;
            }
            client_resume.state = 3;
            client_resume.clock.restart();
            return;
        }
        uint32_t magic = 0;
        bool ok = false;
        uint64_t server_rx = 0;
        packet >> magic >> ok >> server_rx;
        if (!packet || magic != kLinkHelloMagic || !ok
            || !stream.Resume(std::move(client_resume.sock), server_rx)) {
            client_resume.sock.disconnect();
            client_resume.state = 0;
            LinkStartOver("the server cannot resume the session");
            return;
        }
        LinkSetNoDelay(stream.socket());
        client_resume.state = 0;
        client_resume.started = false;
        CableTrace("resume: resumed at %llu bytes sent, %llu received",
            (unsigned long long)server_rx, (unsigned long long)stream.rx_total());
        return;
    }
    }
}

// A server's look for a newcomer at its listening port, and the newcomer's
// hello. A player resuming the session gets its connection back; anyone
// else is turned away, and if one of the players is gone (its connection
// dropped or dead), the session starts over for it to join again.
void LinkServerPollReturner()
{
    if (!returner.pending) {
        sf::SocketSelector sel;
        sel.add(lanlink.tcplistener);
        if (!sel.wait(sf::microseconds(1)))
            return;
        if (lanlink.tcplistener.accept(returner.sock) != sf::Socket::Status::Done)
            return;
        LinkSetNoDelay(returner.sock);
        // Number 0: not a place in the session.
        sf::Packet packet;
        WriteLinkBanner(packet, 0);
        returner.sock.setBlocking(true);
        const sf::Socket::Status st = returner.sock.send(packet);
        returner.sock.setBlocking(false);
        if (st != sf::Socket::Status::Done) {
            returner.sock.disconnect();
            return;
        }
        returner.pending = true;
        returner.clock.restart();
        return;
    }

    sf::Packet hello;
    const sf::Socket::Status st = returner.sock.receive(hello);
    if (st == sf::Socket::Status::Done) {
        uint32_t magic = 0, version = 0;
        uint64_t sid = 0, rx = 0;
        uint16_t id = 0;
        hello >> magic >> version >> sid >> id >> rx;
        const bool ours = hello && magic == kLinkHelloMagic && sid != 0
            && sid == link_session_id && id >= 1 && id <= lanlink.numslaves;
        CableTrace("resume: newcomer says hello: %s, player %u, %llu bytes received", ours
                ? "this session" : "not this session", (unsigned)id + 1, (unsigned long long)rx);
        if (ours && LinkSlaveStream(id).CanResumeFrom(rx)) {
            LinkStream& stream = LinkSlaveStream(id);
            sf::Packet answer;
            answer << kLinkHelloMagic << true << stream.rx_total();
            returner.sock.setBlocking(true);
            const sf::Socket::Status sent = returner.sock.send(answer);
            if (sent == sf::Socket::Status::Done) {
                stream.Resume(std::move(returner.sock), rx);
                LinkSetNoDelay(stream.socket());
                CableTrace("resume: player %d resumed at %llu bytes sent, %llu received",
                    id + 1, (unsigned long long)rx, (unsigned long long)stream.rx_total());
            }
            returner.sock.disconnect();
            returner.pending = false;
            return;
        }
        if (hello && magic == kLinkHelloMagic && sid != 0) {
            sf::Packet answer;
            answer << kLinkHelloMagic << false << (uint64_t)0;
            returner.sock.setBlocking(true);
            (void)returner.sock.send(answer);
        }
    } else if (st != sf::Socket::Status::Disconnected && st != sf::Socket::Status::Error
               && returner.clock.getElapsedTime().asMilliseconds() < kHelloMs) {
        return; // its hello is not in yet
    } else {
        // Its hello never came: nobody's player (a port scan), or one of
        // ours whose new connection broke too, on a path that drops one
        // after another. That one tries again, so the session waits on.
        CableTrace("resume: newcomer left or said nothing (status %d)", (int)st);
        returner.sock.disconnect();
        returner.pending = false;
        return;
    }
    returner.sock.disconnect();
    returner.pending = false;
    for (int i = 1; i <= lanlink.numslaves; i++) {
        LinkStream& stream = LinkSlaveStream(i);
        if (stream.suspended() || !LinkSocketAlive(stream.socket())) {
            LinkStartOver("a player came back without the session");
            return;
        }
    }
}

void LinkResumeMessages()
{
    const bool now = AnyLinkStreamSuspended();
    if (now == link_resuming)
        return;
    link_resuming = now;
    if (now) {
        resume_clock.restart();
        systemScreenMessage(lanlink.server
                ? _("Link lost; waiting for the players to reconnect...")
                : _("Link lost; reconnecting to the server..."));
        CableTrace("resume: connection lost (%s)", lanlink.server ? "server" : "client");
    } else {
        systemScreenMessage(lanlink.server ? _("All players reconnected.")
                                           : _("Reconnected to the server."));
        CableTrace("resume: connection resumed (%s)", lanlink.server ? "server" : "client");
    }
}

// One poll of the resume: the server's look for returning players (twice a
// second while all is well, every poll while one is gone or on its way
// back), the client's reconnect while its connection is suspended.
void LinkResumePoll()
{
    if (!linkDriver || !LinkModeReconnects(linkDriver->mode) || IsLinkReconnecting()
        || gba_connection_state != LINK_OK)
        return;
    if (lanlink.server) {
        if (returner.pending || AnyLinkStreamSuspended()
            || check_clock.getElapsedTime().asMilliseconds() >= 500) {
            check_clock.restart();
            LinkServerPollReturner();
        }
    } else {
        // A connection reset while nothing is sent or awaited -- a game
        // between transfers, one that has stopped clocking the link -- is
        // noticed only by reading it, and the peer cannot resume it without
        // us: the server may be holding its game inside a transfer for it.
        if (!lanlink.tcpsocket.suspended())
            lanlink.tcpsocket.Pump();
        // What came before the connection closed is read first: a server
        // that ended the session said so (its goodbye) and closed, and that
        // session is over, not to be resumed.
        if (lanlink.tcpsocket.suspended() && lanlink.tcpsocket.Buffered() > 0) {
            if (linkDriver->mode == LINK_CABLE_SOCKET) {
                // Whole frames only: the rest of one the connection cut
                // off comes with the resume.
                size_t left = lanlink.tcpsocket.Buffered();
                while (left > 0 && !LinkIsClosing() && !lc.transferring) {
                    lc.CheckConn(0);
                    const size_t now = lanlink.tcpsocket.Buffered();
                    if (now >= left)
                        break;
                    left = now;
                }
            } else if (linkDriver->mode == LINK_GAMEBOY_SOCKET) {
                if (!GBLinkPump())
                    GBLinkDropped();
            }
            if (LinkIsClosing())
                return;
        }
        if (lanlink.tcpsocket.suspended())
            LinkClientResumeStep();
    }
    LinkResumeMessages();
    if (link_resuming && resume_clock.getElapsedTime().asMilliseconds() >= kResumeGiveUpMs)
        LinkStartOver("not resumed in time");
}

// call this to clean up crashed program's shared state
// or to use TCP on same machine (for testing)
// this may be necessary under MSW as well, but I wouldn't know how
void CleanLocalLink()
{
#if defined(VBAM_LINK_FILE_SHM)
    // Everything lives in one file, so dropping it clears the whole session.
    // Only do that when no instance is still attached, otherwise the peers
    // that remain would keep running against a mapping nobody can find.
    const std::string& path = LinkFileShmPath();
    if (path.empty())
        return;
    int fd = open(path.c_str(), O_RDWR | O_CLOEXEC);
    if (fd < 0)
        return;
    if (flock(fd, LOCK_EX | LOCK_NB) == 0)
        LinkFileShmUnlinkFiles();
    close(fd);
#elif !(defined __WIN32__ || defined _WIN32) && !defined(VBAM_LINK_NO_IPC)
    // Crash recovery is automatic these days -- InitIPC sweeps a dead
    // session's leftovers once nobody holds the liveness lock -- so this
    // manual escape hatch only sweeps when it can prove no instance is
    // attached; unguarded, it used to nuke a *live* session's IPC.
    // Under ".init", like InitIPC and CloseIPC, so the lock files can go too.
    LinkInitLock init_lock(LinkLockFilePath(".init"));
    int fd = open(LinkLockFilePath(".flock").c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0666);
    if (fd < 0)
        return;
    if (flock(fd, LOCK_EX | LOCK_NB) == 0) {
        shm_unlink(LinkShmName().c_str());
        for (int i = 0; i < 4; i++) {
            sem_unlink(LinkSemName(i).c_str());
            sem_unlink(LinkDoorbellName(i).c_str());
        }
        sem_unlink(LinkLockSemName().c_str());
        if (init_lock.held()) {
            unlink(LinkLockFilePath(".flock").c_str());
            for (int i = 0; i < 4; i++)
                unlink(LinkAliveFilePath(i).c_str());
            init_lock.Unlink();
        }
    }
    close(fd);
#endif
}

ConnectionState JoyBusConnect()
{
    delete dol;
    booted = false;
    dol = new GBASockClient(joybusHostAddr, joybus_port, joybus_clock_port);
    return LINK_OK;
}

void JoyBusUpdate(int ticks)
{
    lastjoybusupdate += ticks;
    lastcommand += ticks;

    bool joybus_activated = ((READ16LE(&LinkIoMem()[COMM_RCNT])) >> 14) == 3;
    GBA* gba = g_linkGBA;
    gba->gba_joybus_active = dol && gba->gba_joybus_enabled && joybus_activated;

    if ((lastjoybusupdate > nextjoybusupdate)) {
        if (!joybus_activated) {
            if (dol && booted) {
                JoyBusShutdown();
            }

            lastjoybusupdate = 0;
            nextjoybusupdate = 0;
            lastcommand = 0;
            return;
        }

        if (dol && (dol->IsDisconnected() || dol->IsTimedOut()))
            JoyBusShutdown();

        if (!dol)
            JoyBusConnect();

        if (!dol->IsConnected()) {
            nextjoybusupdate = TICKS_PER_FRAME;
            lastjoybusupdate = 0;
            lastcommand = 0;
            return;
        }

        dol->ReceiveClock();
        dol->SpendClock(lastjoybusupdate);
        lastjoybusupdate = 0;

        uint8_t data[GBASockClient::kCommandSize] = { 0 };
        std::vector<uint8_t> resp;

        bool received = dol->ReceiveCommand(data);
        if (!received && !dol->IsDisconnected()
            && (!dol->HasClock() || lastcommand > (TICKS_PER_FRAME * 4))) {
            // The GBA has run for as long as Dolphin has, and waits for it.
            // Not for good: Dolphin may be paused, or the game may be doing
            // something else, and the emulator still has to take the user's
            // input.
            if (dol->WaitForCommand(100)) {
                received = dol->ReceiveCommand(data);
            } else {
                dol->AddClock((int32_t)TICKS_PER_FRAME);
                lastcommand = 0;
            }
        }
        if (dol->IsDisconnected()) {
            JoyBusShutdown();
            nextjoybusupdate = TICKS_PER_SECOND * 2; // try to connect after 2 seconds
            lastcommand = 0;
            return;
        }
        if (!received) {
            nextjoybusupdate = TICKS_PER_SECOND / 40000;
            return;
        }

        const uint8_t cmd = data[0];
        switch (cmd) {
        case JOY_CMD_RESET:
            UPDATE_REG(COMM_JOYCNT, READ16LE(&LinkIoMem()[COMM_JOYCNT]) | JOYCNT_RESET);
            resp.push_back(0x00); // GBA device ID
            resp.push_back(0x04);
            nextjoybusupdate = TICKS_PER_SECOND / BYTES_PER_SECOND;
            break;

        case JOY_CMD_STATUS:
            resp.push_back(0x00); // GBA device ID
            resp.push_back(0x04);

            nextjoybusupdate = TICKS_PER_SECOND / BYTES_PER_SECOND;
            break;

        case JOY_CMD_READ:
            // The game's last write to JOY_TRANS_L/H: the registers
            // themselves read back as 0 (see GBA::CPUUpdateRegister).
            resp.push_back((uint8_t)(gba->joy_trans[0] & 0xff));
            resp.push_back((uint8_t)(gba->joy_trans[0] >> 8));
            resp.push_back((uint8_t)(gba->joy_trans[1] & 0xff));
            resp.push_back((uint8_t)(gba->joy_trans[1] >> 8));

            UPDATE_REG(COMM_JOYCNT, READ16LE(&LinkIoMem()[COMM_JOYCNT]) | JOYCNT_SEND_COMPLETE);
            nextjoybusupdate = TICKS_PER_SECOND / BYTES_PER_SECOND;
            booted = true;
            break;

        case JOY_CMD_WRITE:
            UPDATE_REG(COMM_JOY_RECV_L, (uint16_t)((uint16_t)data[2] << 8) | (uint8_t)data[1]);
            UPDATE_REG(COMM_JOY_RECV_H, (uint16_t)((uint16_t)data[4] << 8) | (uint8_t)data[3]);
            UPDATE_REG(COMM_JOYSTAT, READ16LE(&LinkIoMem()[COMM_JOYSTAT]) | JOYSTAT_RECV);
            UPDATE_REG(COMM_JOYCNT, READ16LE(&LinkIoMem()[COMM_JOYCNT]) | JOYCNT_RECV_COMPLETE);
            nextjoybusupdate = TICKS_PER_SECOND / BYTES_PER_SECOND;
            booted = true;
            break;

        default:
            nextjoybusupdate = TICKS_PER_SECOND / 40000;
            return; // ignore
        }

        resp.push_back((uint8_t)READ16LE(&LinkIoMem()[COMM_JOYSTAT]));

        if (cmd == JOY_CMD_READ) {
            UPDATE_REG(COMM_JOYSTAT, READ16LE(&LinkIoMem()[COMM_JOYSTAT]) & ~JOYSTAT_SEND);
        }

        dol->Send(resp);

        // Generate SIO interrupt if we can
        if (((cmd == JOY_CMD_RESET) || (cmd == JOY_CMD_READ) || (cmd == JOY_CMD_WRITE))
            && (READ16LE(&LinkIoMem()[COMM_JOYCNT]) & JOYCNT_INT_ENABLE)) {
            g_linkGBA->CPURaiseSioIRQ();
        }

        lastcommand = 0;
    }
}

void JoyBusShutdown()
{
    delete dol;
    dol = NULL;
}

#define MAX_CLIENTS (lanlink.numslaves + 1)
int MaxClients() const { return MAX_CLIENTS; }

// Whether a frame of the adapter's is whole: what it says of itself fits in
// it. One that is not is left out, rather than taken in as far as it goes
// with zeros for the rest. `own` is the player the records in it are for (a
// server's frame) or from (a client's).
bool RFUFrameValid(sf::Packet packet, int own, bool from_server) const
{
    auto room = [&packet] {
        bool open = false;
        uint16_t reqid = 0;
        uint32_t word = 0;
        packet >> open >> reqid;
        for (int j = 0; open && j < 7; j++)
            packet >> word;
    };
    auto records = [&packet] {
        uint16_t clientidx = 0;
        uint8_t is_host = 0, count = 0, len = 0, id = 0;
        uint32_t word = 0;
        packet >> clientidx >> is_host >> count;
        for (int j = 0; j <= count && packet; j++) {
            packet >> len;
            for (int k = 0; k < len && packet; k++)
                packet >> word;
            packet >> id;
        }
    };
    if (!from_server)
        room();
    for (int i = 0; i < MAX_CLIENTS && packet; i++) {
        if (from_server ? i == own : i != own)
            records();
        else if (from_server)
            room();
    }
    if (from_server) {
        int32_t time = 0;
        packet >> time;
    }
    return (bool)packet;
}

// One queued packet of a peer's, into the receive ring. The sender's id
// indexes the five-player tables when the game takes the packet (0x26), so
// one out of range from a broken or hostile peer is given its own player's:
// it can no longer write past them. (The length is a byte and the packet
// holds 255 words: it cannot overrun.)
void RFUReadQueued(sf::Packet& packet, rfu_datarec& rec, int from)
{
    packet >> rec.len;
    for (int k = 0; k < rec.len; k++)
        packet >> rec.data[k];
    packet >> rec.gbaid;
    if (!packet || rec.gbaid >= MAX_CLIENTS)
        rec.gbaid = (uint8_t)from;
}

// A record list, a count and one record more than it says (the sender's next
// free place, not data), onto the back of a player's queue. A queue holds
// 255: with that many unread, by a game that has stopped receiving, what
// comes is dropped, where the back going round to the front lost them all.
void RFUTakeRecords(sf::Packet& packet, int queue, int from)
{
    uint8_t count = 0;
    packet >> count;
    for (int j = 0; j <= count && packet; j++) {
        rfu_datarec rec = {};
        RFUReadQueued(packet, rec, from);
        uint8_t& back = rfu_data.rfu_listback[queue];
        if (j == count || !packet || (uint8_t)(back + 1) == rfu_data.rfu_listfront[queue])
            continue;
        rfu_data.rfu_datalist[queue][back] = rec;
        back++;
    }
}

// The most frames the server runs ahead of a slave, about four frames of
// the game's: the exchanges come every 3000 cycles.
static constexpr int RFU_SOCKET_MAX_LEAD = 4 * 280896 / 3000;

// Deserializes every server frame that has arrived; returns how many, or
// -1 once the server is gone.
int RFUClientTakeFrames(RFUClient& client)
{
    int frames = 0;
    for (;;) {
        sf::Packet packet;
        const LinkStream::Result r = lanlink.tcpsocket.ReceivePacket(packet);
        // A goodbye is a packet with no data (see CloseSocket).
        if (r == LinkStream::Result::Dropped
            || (r == LinkStream::Result::Ok && packet.getDataSize() == 0)) {
            systemScreenMessage(_("Server disconnected."));
            RequestLinkClose();
            return -1;
        }
        if (r != LinkStream::Result::Ok)
            return frames; // partial / not ready / suspended: nothing more yet
        // One that is not whole is no exchange: as if it had not come.
        if (!RFUFrameValid(packet, linkid, true))
            continue;
        client.DeSerialize(packet);
        frames++;
    }
}

ConnectionState ConnectUpdateRFUSocket(char* const message, size_t size)
{
    const ConnectionState state = lanlink.server
        ? ServerHandshake(rfu_server.tcpsocket, message, size)
        : ClientHandshake(message, size);

    rfu_data.numgbas = (uint8_t)(lanlink.numslaves + 1);
    log("num gbas: %d\n", rfu_data.numgbas);

    return state;
}

// The GBA wireless RFU (see adapter3.txt)
void StartRFUSocket(uint16_t value)
{
    int siomode = GetSIOMode(value, READ16LE(&LinkIoMem()[COMM_RCNT]));

    if (value)
        rfu_enabled = (siomode == NORMAL32);

    if (((READ16LE(&LinkIoMem()[COMM_SIOCNT]) & 0x5080) == SIO_TRANS_32BIT) && ((value & 0x5080) == (SIO_TRANS_32BIT | SIO_IRQ_ENABLE | SIO_TRANS_START))) { //RFU Reset, may also occur before cable link started
        rfu_data.rfu_listfront[linkid] = 0;
        rfu_data.rfu_listback[linkid] = 0;
    }

    if (!rfu_enabled) {
        if ((value & 0x5080) == (SIO_TRANS_32BIT | SIO_IRQ_ENABLE | SIO_TRANS_START)) { //0x5083 //game tried to send wireless command but w/o the adapter
            if (READ16LE(&LinkIoMem()[COMM_SIOCNT]) & SIO_IRQ_ENABLE) //IRQ Enable
            {
                g_linkGBA->CPURaiseSioIRQ(); //Serial Communication
            }
            value &= ~SIO_TRANS_START; //Start bit.7 reset //may cause the game to retry sending again
            value |= SIO_TRANS_FLAG_SEND_DISABLE; //SO bit.3 set automatically upon transfer completion
            transfer_direction = SENDING;
        }
        return;
    }

    uint32_t CurCOM = 0, CurDAT = 0;

    switch (GetSIOMode(value, READ16LE(&LinkIoMem()[COMM_RCNT]))) {
    case NORMAL8:
        rfu_polarity = 0;
        g_linkGBA->SioStandaloneSiocntWrite(value);
        return;
    case MULTIPLAYER:
    case UART:
        // The wireless adapter does not participate in Multi or UART
        // mode: bare-console stand-alone semantics.
        g_linkGBA->SioStandaloneSiocntWrite(value);
        return;
        break;
    case NORMAL32:
        //don't do anything if previous cmd aren't sent yet, may fix Boktai2 Not Detecting wireless adapter
        //if (transfer_direction == RECEIVING)
        //{
        //	UPDATE_REG(COMM_SIOCNT, value);
        //	return;
        //}

        //Moving this to the bottom might prevent Mario Golf Adv from Occasionally Not Detecting wireless adapter
        if (value & SIO_TRANS_FLAG_SEND_DISABLE) //Transfer Enable Flag Send (SO.bit.3, 1=Disable Transfer/Not Ready)
            value &= ~SIO_TRANS_FLAG_RECV_ENABLE; //Transfer enable flag receive (0=Enable Transfer/Ready, SI.bit.2=SO.bit.3 of otherside)	// A kind of acknowledge procedure
        else //(SO.Bit.3, 0=Enable Transfer/Ready)
            value |= SIO_TRANS_FLAG_RECV_ENABLE; //SI.bit.2=1 (otherside is Not Ready)

        if ((value & (SIO_INT_CLOCK | SIO_TRANS_FLAG_RECV_ENABLE)) == SIO_INT_CLOCK)
            value |= SIO_INT_CLOCK_SEL_2MHZ; //wireless always use 2Mhz speed right? this will fix MarioGolfAdv Not Detecting wireless

        if (value & SIO_TRANS_START) //start/busy bit
        {
            if ((value & (SIO_INT_CLOCK | SIO_INT_CLOCK_SEL_2MHZ)) == SIO_INT_CLOCK)
                rfu_transfer_end = 2048;
            else
                rfu_transfer_end = 256;

            uint16_t siodata_h = READ16LE(&LinkIoMem()[COMM_SIODATA32_H]);
            RfuTrace("sock st=%d out=%08X cnt=%04X cmd=%02X pol=%d",
                rfu_state, READ32LE(&LinkIoMem()[COMM_SIODATA32_L]), value,
                rfu_cmd, rfu_polarity);
            switch (rfu_state) {
            case RFU_INIT:
                if (READ32LE(&LinkIoMem()[COMM_SIODATA32_L]) == 0xb0bb8001) {
                    rfu_state = RFU_COMM; // end of startup
                    rfu_initialized = true;
                    value &= ~SIO_TRANS_FLAG_RECV_ENABLE; //0xff7b; //Bit.2 need to be 0 to indicate a finished initialization to fix MarioGolfAdv from occasionally Not Detecting wireless adapter (prevent it from sending 0x7FFE8001 comm)?
                    rfu_polarity = 0; //not needed?
                }
                rfu_buf = (READ16LE(&LinkIoMem()[COMM_SIODATA32_L]) << 16) | siodata_h;
                break;
            case RFU_COMM:
                CurCOM = READ32LE(&LinkIoMem()[COMM_SIODATA32_L]);
                if (siodata_h == 0x9966) //initialize cmd
                {
                    uint8_t tmpcmd = (uint8_t)CurCOM;
                    if (tmpcmd != 0x10 && tmpcmd != 0x11 && tmpcmd != 0x13 && tmpcmd != 0x14 && tmpcmd != 0x16 && tmpcmd != 0x17 && tmpcmd != 0x19 && tmpcmd != 0x1a && tmpcmd != 0x1b && tmpcmd != 0x1c && tmpcmd != 0x1d && tmpcmd != 0x1e && tmpcmd != 0x1f && tmpcmd != 0x20 && tmpcmd != 0x21 && tmpcmd != 0x24 && tmpcmd != 0x25 && tmpcmd != 0x26 && tmpcmd != 0x27 && tmpcmd != 0x30 && tmpcmd != 0x32 && tmpcmd != 0x33 && tmpcmd != 0x34 && tmpcmd != 0x3d && tmpcmd != 0xa8 && tmpcmd != 0xee) {
                    }
                    rfu_counter = 0;
                    if ((rfu_qsend2 = rfu_qsend = LinkIoMem()[0x121]) != 0) { //COMM_SIODATA32_L+1, following data [to send]
                        rfu_state = RFU_SEND;
                    }
                    if (LinkIoMem()[COMM_SIODATA32_L] == 0xee) { //0xee cmd shouldn't override previous cmd
                        rfu_lastcmd = rfu_cmd2;
                        rfu_cmd2 = LinkIoMem()[COMM_SIODATA32_L];
                    } else {
                        rfu_lastcmd = rfu_cmd;
                        rfu_cmd = LinkIoMem()[COMM_SIODATA32_L];
                        rfu_cmd2 = 0;
                        if (rfu_cmd == 0x27 || rfu_cmd == 0x37) {
                            rfu_lastcmd2 = rfu_cmd;
                            rfu_lasttime = linktime;
                        } else if (rfu_cmd == 0x24) { //non-important data shouldn't overwrite important data from 0x25
                            rfu_lastcmd2 = rfu_cmd;
                            rfu_cansend = false;
                            //previous important data need to be received successfully before sending another important data
                            rfu_lasttime = linktime; //just to mark the last time a data being sent
                            if (rfu_data.rfu_q[linkid] < 2) { //can overwrite now
                                rfu_cansend = true;
                                rfu_data.rfu_q[linkid] = 0; //rfu_qsend;
                                rfu_data.rfu_qid[linkid] = 0;
                            } else if (!speedhack)
                                rfu_waiting = true; //don't wait with speedhack
                        } else if (rfu_cmd == 0x25 || rfu_cmd == 0x35) {
                            rfu_lastcmd2 = rfu_cmd;
                            rfu_cansend = false;
                            //previous important data need to be received successfully before sending another important data
                            rfu_lasttime = linktime;
                            if (rfu_data.rfu_q[linkid] < 2) {
                                rfu_cansend = true;
                                rfu_data.rfu_q[linkid] = 0; //rfu_qsend;
                                rfu_data.rfu_qid[linkid] = 0;
                            } else if (!speedhack)
                                rfu_waiting = true; //don't wait with speedhack
                        } else if (rfu_cmd == 0xa8 || rfu_cmd == 0xb6) {
                            //wait for [important] data when previously sent is important data, might only need to wait for the 1st 0x25 cmd
                        } else if (rfu_cmd == 0x11 || rfu_cmd == 0x1a || rfu_cmd == 0x26) {
                            if (rfu_lastcmd2 == 0x24)
                                rfu_waiting = true;
                        }
                    }
                    if (rfu_waiting)
                        rfu_buf = READ32LE(&LinkIoMem()[COMM_SIODATA32_L]);
                    else
                        rfu_buf = 0x80000000;
                } else if (siodata_h == 0x8000) //finalize cmd, the game will send this when polarity reversed (expecting something)
                {
                    rfu_qrecv_broadcast_data_len = 0;
                    if (rfu_cmd2 == 0xee) {
                        if (rfu_masterdata[0] == 2) //is this value of 2 related to polarity?
                            rfu_polarity = 0; //to normalize polarity after finalize looks more proper
                        rfu_buf = 0x99660000 | (rfu_qrecv_broadcast_data_len << 8) | (rfu_cmd2 ^ 0x80);
                    } else {
                        switch (rfu_cmd) {
                        case 0x1a: // check if someone joined
                            if (rfu_data.rfu_is_host[linkid]) {
                                gbaidx = gbaid;

                                do {
                                    gbaidx = (gbaidx + 1) % rfu_data.numgbas; // check this numgbas = 3, gbaid = 0, gbaidx = 1,
                                    if (gbaidx != linkid && rfu_data.rfu_reqid[gbaidx] == (linkid << 3) + 0x61f1) {
                                        rfu_masterdata[rfu_qrecv_broadcast_data_len++] = (gbaidx << 3) + 0x61f1;
                                    }
                                } while (gbaidx != gbaid && rfu_data.numgbas >= 2);

                                if (rfu_qrecv_broadcast_data_len > 0) {
                                    bool ok = false;
                                    for (int i = 0; i < rfu_numclients; i++)
                                        if ((rfu_clientlist[i] & 0xffff) == rfu_masterdata[0]) {
                                            ok = true;
                                            break;
                                        }
                                    if (!ok) {
                                        rfu_curclient = rfu_numclients;
                                        rfu_data.rfu_clientidx[(rfu_masterdata[0] - 0x61f1) >> 3] = rfu_numclients;
                                        rfu_clientlist[rfu_numclients] = rfu_masterdata[0] | (rfu_numclients << 16);
                                        rfu_numclients++;
                                        gbaid = (rfu_masterdata[0] - 0x61f1) >> 3;
                                        rfu_data.rfu_signal[gbaid] = 0xffffffff >> ((3 - (rfu_numclients - 1)) << 3);
                                    }
                                    if (gbaid == linkid) {
                                        gbaid = (rfu_masterdata[0] - 0x61f1) >> 3;
                                    }
                                    rfu_state = RFU_RECV;
                                }
                            }
                            if (rfu_numclients > 0) {
                                for (int i = 0; i < rfu_numclients; i++)
                                    rfu_masterdata[i] = rfu_clientlist[i];
                            }
                            rfu_id = (uint16_t)((gbaid << 3) + 0x61f1);
                            rfu_cmd ^= 0x80;
                            break;
                        case 0x1f: // join a room as client
                            // TODO: to fix infinte send&recv w/o giving much cance to update the screen when both side acting as client
                            // on MarioGolfAdv lobby(might be due to leftover data when switching from host to join mode at the same time?)
                            rfu_id = (uint16_t)rfu_masterdata[0];
                            gbaid = (rfu_id - 0x61f1) >> 3;
                            // The id is a room's that a peer broadcast:
                            // one that names no player is ours (no join),
                            // not an index past the player tables.
                            if (gbaid < 0 || gbaid >= rfu_data.numgbas || gbaid >= 5) {
                                gbaid = linkid;
                                rfu_id = (uint16_t)((linkid << 3) + 0x61f1);
                            }
                            rfu_idx = rfu_id;
                            gbaidx = gbaid;
                            rfu_lastcmd2 = 0;
                            numtransfers = 0;
                            rfu_data.rfu_q[linkid] = 0; //to prevent leftover data from previous session received immediately in the new session
                            rfu_data.rfu_reqid[linkid] = rfu_id;
                            // TODO:might failed to reset rfu_request when being accessed by otherside at the same time, sometimes both acting
                            // as client but one of them still have request[linkid]!=0 //to prevent both GBAs from acting as Host, client can't
                            // be a host at the same time
                            rfu_data.rfu_is_host[linkid] = 0;
                            if (linkid != gbaid) {
                                rfu_data.rfu_signal[linkid] = 0x00ff;
                                rfu_data.rfu_is_host[gbaid] |= 1 << linkid; // tells the other GBA(a host) that someone(a client) is joining
                                log("%09d: joining room: signal: %d   linkid: %d  gbaid: %d\n", linktime, rfu_data.rfu_signal[linkid], linkid, gbaid);
                            }
                            rfu_cmd ^= 0x80;
                            break;
                        case 0x1e: // receive broadcast data
                            numtransfers = 0;
                            rfu_numclients = 0;
                            rfu_data.rfu_is_host[linkid] = 0; //to prevent both GBAs from acting as Host and thinking both of them have Client?
                            rfu_data.rfu_q[linkid] = 0; //to prevent leftover data from previous session received immediately in the new session
                            // fallthrough
                        case 0x1d: // no visible difference
                            rfu_data.rfu_is_host[linkid] = 0;
                            memset(rfu_masterdata, 0, sizeof(rfu_data.rfu_broadcastdata[linkid]));
                            rfu_qrecv_broadcast_data_len = 0;
                            for (int i = 0; i < rfu_data.numgbas; i++) {
                                if (i != linkid && rfu_data.rfu_broadcastdata[i][0]) {
                                    memcpy(&rfu_masterdata[rfu_qrecv_broadcast_data_len], rfu_data.rfu_broadcastdata[i], sizeof(rfu_data.rfu_broadcastdata[i]));
                                    rfu_qrecv_broadcast_data_len += 7;
                                }
                            }
                            // is this needed? to prevent MarioGolfAdv from joining it's own room when switching
                            // from host to client mode due to left over room data in the game buffer?
                            // if(rfu_qrecv==0) rfu_qrecv = 7;
                            if (rfu_qrecv_broadcast_data_len > 0) {
                                log("%09d: switching to RFU_RECV (broadcast)\n", linktime);
                                rfu_state = RFU_RECV;
                            }
                            rfu_polarity = 0;
                            rfu_counter = 0;
                            rfu_cmd ^= 0x80;
                            break;
                        case 0x16: // send broadcast data (ie. room name)
                            //start broadcasting here may cause client to join other client in pokemon coloseum
                            rfu_cmd ^= 0x80;
                            break;
                        case 0x11: // get signal strength
                            //Switch remote id
                            //check signal
                            if (rfu_data.numgbas >= 2 && (rfu_data.rfu_is_host[linkid] | rfu_data.rfu_is_host[gbaid])) //signal only good when connected
                                if (rfu_ishost) { //update, just incase there are leaving clients
                                    uint8_t rfureq = rfu_data.rfu_is_host[linkid];
                                    uint8_t oldnum = rfu_numclients;
                                    rfu_numclients = 0;
                                    for (int i = 0; i < 8; i++) {
                                        if (rfureq & 1)
                                            rfu_numclients++;
                                        rfureq >>= 1;
                                    }
                                    if (rfu_numclients > oldnum)
                                        rfu_numclients = oldnum; //must not be higher than old value, which means the new client haven't been processed by 0x1a cmd yet
                                    rfu_data.rfu_signal[linkid] = 0xffffffff >> ((4 - rfu_numclients) << 3);
                                } else
                                    rfu_data.rfu_signal[linkid] = rfu_data.rfu_signal[gbaid];
                            else
                                rfu_data.rfu_signal[linkid] = 0;
                            if (rfu_qrecv_broadcast_data_len == 0) {
                                rfu_qrecv_broadcast_data_len = 1;
                                rfu_masterdata[0] = (uint32_t)rfu_data.rfu_signal[linkid];
                            }
                            if (rfu_qrecv_broadcast_data_len > 0) {
                                rfu_state = RFU_RECV;
                                rfu_masterdata[rfu_qrecv_broadcast_data_len - 1] = (uint32_t)rfu_data.rfu_signal[gbaid];
                            }
                            rfu_cmd ^= 0x80;
                            break;
                        case 0x33: // rejoin status check?
                            if (rfu_data.rfu_signal[linkid] || numtransfers == 0)
                                rfu_masterdata[0] = 0;
                            else //0=success
                                rfu_masterdata[0] = (uint32_t)-1; //0xffffffff; //1=failed, 2++ = reserved/invalid, we use invalid value to let the game retries 0x33 until signal restored
                            rfu_cmd ^= 0x80;
                            rfu_state = RFU_RECV;
                            rfu_qrecv_broadcast_data_len = 1;
                            break;
                        case 0x14: // reset current client index and error check?
                            if ((rfu_data.rfu_signal[linkid] || numtransfers == 0) && gbaid != linkid)
                                rfu_masterdata[0] = ((!rfu_ishost ? 0x100 : 0 + rfu_data.rfu_clientidx[gbaid]) << 16) | ((gbaid << 3) + 0x61f1);
                            rfu_masterdata[0] = 0; //0=error, non-zero=good?
                            rfu_cmd ^= 0x80;
                            rfu_state = RFU_RECV;
                            rfu_qrecv_broadcast_data_len = 1;
                            break;
                        case 0x13: // error check?
                            if (rfu_data.rfu_signal[linkid] || numtransfers == 0 || rfu_initialized) {
                                rfu_masterdata[0] = ((rfu_ishost ? 0x100 : 0 + rfu_data.rfu_clientidx[linkid]) << 16) | ((linkid << 3) + 0x61f1);
                            } else //high word should be 0x0200 ? is 0x0200 means 1st client and 0x4000 means 2nd client?
                            {
                                log("%09d: error status\n", linktime);
                                rfu_masterdata[0] = 0; //0=error, non-zero=good?
                            }
                            rfu_cmd ^= 0x80;
                            rfu_state = RFU_RECV;
                            rfu_qrecv_broadcast_data_len = 1;
                            break;
                        case 0x20: // client, this has something to do with 0x1f
                            rfu_masterdata[0] = (rfu_data.rfu_clientidx[linkid]) << 16; //needed for client
                            rfu_masterdata[0] |= (linkid << 3) + 0x61f1; //0x1234; //0x641b; //max id value? Encryption key or Station Mode? (0xFBD9/0xDEAD=Access Point mode?)
                            rfu_data.rfu_q[linkid] = 0; //to prevent leftover data from previous session received immediately in the new session
                            rfu_data.rfu_is_host[linkid] = 0; //TODO:may not works properly, sometimes both acting as client but one of them still have request[linkid]!=0 //to prevent both GBAs from acting as Host, client can't be a host at the same time
                            if (rfu_data.rfu_signal[gbaid] < rfu_data.rfu_signal[linkid])
                                rfu_data.rfu_signal[gbaid] = rfu_data.rfu_signal[linkid];

                            rfu_polarity = 0;
                            rfu_state = RFU_RECV;
                            rfu_qrecv_broadcast_data_len = 1;
                            rfu_cmd ^= 0x80;
                            break;
                        case 0x21: // client, this too
                            rfu_masterdata[0] = (rfu_data.rfu_clientidx[linkid]) << 16; //not needed?
                            rfu_masterdata[0] |= (linkid << 3) + 0x61f1; //0x641b; //max id value? Encryption key or Station Mode? (0xFBD9/0xDEAD=Access Point mode?)
                            rfu_data.rfu_q[linkid] = 0; //to prevent leftover data from previous session received immediately in the new session
                            rfu_data.rfu_is_host[linkid] = 0; //TODO:may not works properly, sometimes both acting as client but one of them still have request[linkid]!=0 //to prevent both GBAs from acting as Host, client can't be a host at the same time
                            rfu_polarity = 0;
                            rfu_state = RFU_RECV; //3;
                            rfu_qrecv_broadcast_data_len = 1;
                            rfu_cmd ^= 0x80;
                            break;

                        case 0x19: // server bind/start listening for client to join, may be used in the middle of host<->client communication w/o causing clients to dc?
                            rfu_data.rfu_q[linkid] = 0; //to prevent leftover data from previous session received immediately in the new session
                            rfu_data.rfu_broadcastdata[linkid][0] = (linkid << 3) + 0x61f1; //start broadcasting room name
                            rfu_data.rfu_clientidx[linkid] = 0;
                            rfu_ishost = true;
                            rfu_cmd ^= 0x80;
                            break;

                        case 0x1c: //client, might reset some data?
                            rfu_ishost = false; //TODO: prevent both GBAs act as client but one of them have rfu_request[linkid]!=0 on MarioGolfAdv lobby
                            rfu_numclients = 0;
                            rfu_curclient = 0;
                            rfu_data.rfu_listfront[linkid] = 0;
                            rfu_data.rfu_listback[linkid] = 0;
                            rfu_data.rfu_q[linkid] = 0; //to prevent leftover data from previous session received immediately in the new session
                            // fallthrough
                        case 0x1b: //host, might reset some data? may be used in the middle of host<->client communication w/o causing clients to dc?
                            rfu_data.rfu_broadcastdata[linkid][0] = 0; //0 may cause player unable to join in pokemon union room?
                            rfu_cmd ^= 0x80;
                            break;

                        case 0x30: //reset some data
                            if (linkid != gbaid) { //(rfu_data.numgbas >= 2)
                                rfu_data.rfu_is_host[gbaid] &= ~(1 << linkid); //rfu_data.rfu_request[gbaid] = 0;
                            }
                            while (rfu_data.rfu_signal[linkid]) {
                                rfu_data.rfu_signal[linkid] = 0;
                                rfu_data.rfu_is_host[linkid] = 0; //There is a possibility where rfu_request/signal didn't get zeroed here when it's being read by the other GBA at the same time
                            }
                            rfu_data.rfu_listfront[linkid] = 0;
                            rfu_data.rfu_listback[linkid] = 0;
                            rfu_data.rfu_q[linkid] = 0; //to prevent leftover data from previous session received immediately in the new session
                            rfu_data.rfu_proto[linkid] = 0;
                            rfu_data.rfu_reqid[linkid] = 0;
                            rfu_data.rfu_linktime[linkid] = 0;
                            rfu_data.rfu_gdata[linkid] = 0;
                            rfu_data.rfu_broadcastdata[linkid][0] = 0;
                            rfu_polarity = 0; //is this included?
                            numtransfers = 0;
                            rfu_numclients = 0;
                            rfu_curclient = 0;
                            rfu_cmd ^= 0x80;
                            break;

                        case 0x3d: // init/reset rfu data
                            rfu_initialized = false;
                            // fallthrough
                        case 0x10: // init/reset rfu data
                            if (linkid != gbaid) { //(rfu_data.numgbas >= 2)
                                rfu_data.rfu_is_host[gbaid] &= ~(1 << linkid); //rfu_data.rfu_request[gbaid] = 0;
                            }
                            while (rfu_data.rfu_signal[linkid]) {
                                rfu_data.rfu_signal[linkid] = 0;
                                rfu_data.rfu_is_host[linkid] = 0; //There is a possibility where rfu_request/signal didn't get zeroed here when it's being read by the other GBA at the same time
                            }
                            rfu_data.rfu_listfront[linkid] = 0;
                            rfu_data.rfu_listback[linkid] = 0;
                            rfu_data.rfu_q[linkid] = 0; //to prevent leftover data from previous session received immediately in the new session
                            rfu_data.rfu_proto[linkid] = 0;
                            rfu_data.rfu_reqid[linkid] = 0;
                            rfu_data.rfu_linktime[linkid] = 0;
                            rfu_data.rfu_gdata[linkid] = 0;
                            rfu_data.rfu_broadcastdata[linkid][0] = 0;
                            rfu_polarity = 0; //is this included?
                            numtransfers = 0;
                            rfu_numclients = 0;
                            rfu_curclient = 0;
                            rfu_id = 0;
                            rfu_idx = 0;
                            gbaid = linkid;
                            gbaidx = gbaid;
                            rfu_ishost = false;
                            rfu_qrecv_broadcast_data_len = 0;
                            rfu_cmd ^= 0x80;
                            break;

                        case 0x36: //does it expect data returned?
                        case 0x26:
                            //Switch remote id to available data
                            bool ok;
                            int ctr;
                            ctr = 0;
                            if (rfu_data.rfu_listfront[linkid] != rfu_data.rfu_listback[linkid]) //data existed
                                do {
                                    uint8_t qdata_len = rfu_data.rfu_datalist[linkid][rfu_data.rfu_listfront[linkid]].len; //(uint8_t)rfu_data.rfu_qlist[linkid][rfu_data.rfu_listfront[linkid]];
                                    ok = false;
                                    if (qdata_len != rfu_qrecv_broadcast_data_len)
                                        ok = true;
                                    else
                                        for (int i = 0; i < qdata_len; i++)
                                            if (rfu_data.rfu_datalist[linkid][rfu_data.rfu_listfront[linkid]].data[i] != rfu_masterdata[i]) {
                                                ok = true;
                                                break;
                                            } // dupe data check

                                    if (qdata_len == 0 && ctr == 0)
                                        ok = true; //0-size data

                                    // As the IPC path does: a packet that
                                    // differs from the one in hand is left
                                    // queued for the next receive. This
                                    // took the newest of the peer's queued
                                    // packets and dropped the rest, which
                                    // the drain of every arrived frame
                                    // (RFUClient::Recv) queues together
                                    // whenever one side is a frame behind:
                                    // the games lost blocks (a trade's
                                    // party data) and gave the session up.
                                    if (ok && (rfu_qrecv_broadcast_data_len < 2 || qdata_len > 1)) {
                                        if (rfu_qrecv_broadcast_data_len > 1) //stop here if next data is different than currently unprocessed non-ping data
                                            break;

                                        if (qdata_len >= rfu_qrecv_broadcast_data_len) {
                                            rfu_masterq = rfu_qrecv_broadcast_data_len = qdata_len;
                                            gbaid = rfu_data.rfu_datalist[linkid][rfu_data.rfu_listfront[linkid]].gbaid;
                                            rfu_id = (uint16_t)((gbaid << 3) + 0x61f1);
                                            if (rfu_ishost) {
                                                rfu_curclient = (uint8_t)rfu_data.rfu_clientidx[gbaid];
                                            }
                                            if (rfu_qrecv_broadcast_data_len != 0) { //data size > 0
                                                memcpy(rfu_masterdata, rfu_data.rfu_datalist[linkid][rfu_data.rfu_listfront[linkid]].data, std::min(rfu_masterq << 2, (int)sizeof(rfu_masterdata)));
                                            }
                                        }
                                    }

                                    rfu_data.rfu_listfront[linkid]++;
                                    ctr++;

                                    ok = (rfu_data.rfu_listfront[linkid] != rfu_data.rfu_listback[linkid] && rfu_data.rfu_datalist[linkid][rfu_data.rfu_listfront[linkid]].gbaid == gbaid);
                                } while (ok);

                            if (rfu_qrecv_broadcast_data_len > 0) { //data was available
                                rfu_state = RFU_RECV;
                                rfu_counter = 0;
                                rfu_lastcmd2 = 0;

                                //Switch remote id to next remote id
                            }
                            rfu_cmd ^= 0x80;
                            break;

                        case 0x24: // send [non-important] data (used by server often)
                            rfu_data.rfu_linktime[linkid] = linktime; //save the ticks before reseted to zero

			    // rfu_qsend2 >= 0 due to being `uint8_t`
                            if (rfu_cansend) {
                                if (rfu_ishost) {
                                    for (int j = 0; j < rfu_data.numgbas; j++)
                                        if (j != linkid) {
                                            memcpy(rfu_data.rfu_datalist[j][rfu_data.rfu_listback[j]].data, rfu_masterdata, 4 * rfu_qsend2);
                                            rfu_data.rfu_datalist[j][rfu_data.rfu_listback[j]].gbaid = (uint8_t)linkid;
                                            rfu_data.rfu_datalist[j][rfu_data.rfu_listback[j]].len = rfu_qsend2;
                                            rfu_data.rfu_datalist[j][rfu_data.rfu_listback[j]].time = linktime;
                                            rfu_data.rfu_listback[j]++;
                                        }
                                } else if (linkid != gbaid) {
                                    memcpy(rfu_data.rfu_datalist[gbaid][rfu_data.rfu_listback[gbaid]].data, rfu_masterdata, 4 * rfu_qsend2);
                                    rfu_data.rfu_datalist[gbaid][rfu_data.rfu_listback[gbaid]].gbaid = (uint8_t)linkid;
                                    rfu_data.rfu_datalist[gbaid][rfu_data.rfu_listback[gbaid]].len = rfu_qsend2;
                                    rfu_data.rfu_datalist[gbaid][rfu_data.rfu_listback[gbaid]].time = linktime;
                                    rfu_data.rfu_listback[gbaid]++;
                                }
                            } else {
                                log("IgnoredSend[%02X] %d\n", rfu_cmd, rfu_qsend2);
                            }
                            rfu_cmd ^= 0x80;
                            break;

                        case 0x25: // send [important] data & wait for [important?] reply data
                        case 0x35: // send [important] data & wait for [important?] reply data
                            rfu_data.rfu_linktime[linkid] = linktime; //save the ticks before changed to synchronize performance

                            if (rfu_cansend && rfu_qsend2 > 0) {
                                if (rfu_ishost) {
                                    for (int j = 0; j < rfu_data.numgbas; j++)
                                        if (j != linkid) {
                                            memcpy(rfu_data.rfu_datalist[j][rfu_data.rfu_listback[j]].data, rfu_masterdata, 4 * rfu_qsend2);
                                            rfu_data.rfu_datalist[j][rfu_data.rfu_listback[j]].gbaid = (uint8_t)linkid;
                                            rfu_data.rfu_datalist[j][rfu_data.rfu_listback[j]].len = rfu_qsend2;
                                            rfu_data.rfu_datalist[j][rfu_data.rfu_listback[j]].time = linktime;
                                            rfu_data.rfu_listback[j]++;
                                        }
                                } else if (linkid != gbaid) {
                                    memcpy(rfu_data.rfu_datalist[gbaid][rfu_data.rfu_listback[gbaid]].data, rfu_masterdata, 4 * rfu_qsend2);
                                    rfu_data.rfu_datalist[gbaid][rfu_data.rfu_listback[gbaid]].gbaid = (uint8_t)linkid;
                                    rfu_data.rfu_datalist[gbaid][rfu_data.rfu_listback[gbaid]].len = rfu_qsend2;
                                    rfu_data.rfu_datalist[gbaid][rfu_data.rfu_listback[gbaid]].time = linktime;
                                    rfu_data.rfu_listback[gbaid]++;
                                }
                            } else {
                                log("IgnoredSend[%02X] %d\n", rfu_cmd, rfu_qsend2);
                            }
                            // fallthrough
                        //TODO: there is still a chance for 0x25 to be used at the same time on both GBA (both GBAs acting as client but keep sending & receiving using 0x25 & 0x26 for infinity w/o updating the screen much)
                        //Waiting here for previous data to be received might be too late! as new data already sent before finalization cmd
                        case 0x27: // wait for data ?
                        case 0x37: // wait for data ?
                            rfu_data.rfu_linktime[linkid] = linktime; //save the ticks before changed to synchronize performance

                            if (rfu_ishost) {
                                for (int j = 0; j < rfu_data.numgbas; j++)
                                    if (j != linkid) {
                                        rfu_data.rfu_datalist[j][rfu_data.rfu_listback[j]].gbaid = (uint8_t)linkid;
                                        rfu_data.rfu_datalist[j][rfu_data.rfu_listback[j]].len = 0; //rfu_qsend2;
                                        rfu_data.rfu_datalist[j][rfu_data.rfu_listback[j]].time = linktime;
                                        rfu_data.rfu_listback[j]++;
                                    }
                            } else if (linkid != gbaid) {
                                rfu_data.rfu_datalist[gbaid][rfu_data.rfu_listback[gbaid]].gbaid = (uint8_t)linkid;
                                rfu_data.rfu_datalist[gbaid][rfu_data.rfu_listback[gbaid]].len = 0; //rfu_qsend2;
                                rfu_data.rfu_datalist[gbaid][rfu_data.rfu_listback[gbaid]].time = linktime;
                                rfu_data.rfu_listback[gbaid]++;
                            }
                            rfu_cmd ^= 0x80;
                            break;

                        case 0xee: //is this need to be processed?
                            rfu_cmd ^= 0x80;
                            rfu_polarity = 1;
                            break;

                        case 0x17: // setup or something ?
                        default:
                            rfu_cmd ^= 0x80;
                            break;

                        case 0xa5: //	2nd part of send&wait function 0x25
                        case 0xa7: //	2nd part of wait function 0x27
                        case 0xb5: //	2nd part of send&wait function 0x35?
                        case 0xb7: //	2nd part of wait function 0x37?
                            if (rfu_data.rfu_listfront[linkid] != rfu_data.rfu_listback[linkid]) {
                                rfu_polarity = 1; //reverse polarity to make the game send 0x80000000 command word (to be replied with 0x99660028 later by the adapter)
                                if (rfu_cmd == 0xa5 || rfu_cmd == 0xa7)
                                    rfu_cmd = 0x28;
                                else
                                    rfu_cmd = 0x36; //there might be 0x29 also //don't return 0x28 yet until there is incoming data (or until 500ms-6sec timeout? may reset RFU after timeout)
                            } else
                                rfu_waiting = true;
                            //prevent GBAs from sending data at the same time (which may cause waiting at the same time in the case of 0x25), also gives time for the other side to read the data

                            if (rfu_waiting) {
                                rfu_transfer_end = 1; //(rfu_masterq + rfu_qsend2 + 1) * 2500;
                            }

                            if (rfu_waiting && rfu_transfer_end < 0)
                                rfu_transfer_end = 0;

                            break;
                        }
                        if (!rfu_waiting)
                            rfu_buf = 0x99660000 | (rfu_qrecv_broadcast_data_len << 8) | rfu_cmd;
                        else
                            rfu_buf = READ32LE(&LinkIoMem()[COMM_SIODATA32_L]);
                    }
                } else { //unknown COMM word
                    // Three cases land here:
                    //  1. The game's RFU library restarts the adapter login
                    //     mid-session: the first handshake word carries the
                    //     "NI" key halfword in the LSBs (e.g. 0x7FFF494E when
                    //     our last reply was 0x8000xxxx). Drop back to
                    //     RFU_INIT with a clean slate so the NINTENDO
                    //     handshake is served by the login echo; stale
                    //     polarity/command state from the aborted session
                    //     would otherwise flip the SI bit during login and
                    //     make the library retry forever.
                    //  2. A stray login-tail word with the 0x7FF prefix
                    //     (MarioGolfAdv sends 0x7FFE8001 when a client exits
                    //     the lobby): must NOT reset the state machine or the
                    //     game shows "Linking error" instead of continuing.
                    //     (The old `>> 24 != 0x7ff` guard meant this but a
                    //     byte can never equal 0x7ff, so it always reset.)
                    //  3. Garbage: resync via a fresh login.
                    const uint32_t com = READ32LE(&LinkIoMem()[COMM_SIODATA32_L]);
                    log("%09d: UnkCOM %08X  %04X  %08X %08X\n", linktime, com, PrevVAL, PrevCOM, PrevDAT);
                    if ((com & 0xFFFF) == 0x494E) { // login restart ("NI")
                        rfu_state = RFU_INIT;
                        rfu_polarity = 0;
                        rfu_cmd = 0;
                        rfu_cmd2 = 0;
                        rfu_lastcmd = 0;
                        rfu_lastcmd2 = 0;
                        rfu_waiting = false;
                    } else if ((com >> 20) != 0x7ff) {
                        rfu_state = RFU_INIT;
                    }
                    rfu_buf = (READ16LE(&LinkIoMem()[COMM_SIODATA32_L]) << 16) | siodata_h;
                }
                break;

            case RFU_SEND: //data following after initialize cmd
                CurDAT = READ32LE(&LinkIoMem()[COMM_SIODATA32_L]);
                if (--rfu_qsend == 0) {
                    rfu_state = RFU_COMM;
                }

                switch (rfu_cmd) {
                case 0x16:
                    if (rfu_counter < kRfuBroadcastPayloadWords) {
                        rfu_data.rfu_broadcastdata[linkid][1 + rfu_counter] =
                            READ32LE(&LinkIoMem()[COMM_SIODATA32_L]);
                    }
                    rfu_counter++;
                    break;

                case 0x17:
                    rfu_masterdata[rfu_counter++] = READ32LE(&LinkIoMem()[COMM_SIODATA32_L]);
                    break;

                case 0x1f:
                    rfu_masterdata[rfu_counter++] = READ32LE(&LinkIoMem()[COMM_SIODATA32_L]);
                    break;

                case 0x24:
                //if(rfu_data.rfu_proto[linkid]) break; //important data from 0x25 shouldn't be overwritten by 0x24
                case 0x25:
                case 0x35:
                    rfu_masterdata[rfu_counter++] = READ32LE(&LinkIoMem()[COMM_SIODATA32_L]);
                    break;

                default:
                    rfu_masterdata[rfu_counter++] = READ32LE(&LinkIoMem()[COMM_SIODATA32_L]);
                    break;
                }
                rfu_buf = 0x80000000;
                break;

            case RFU_RECV: //data following after finalize cmd
                if (--rfu_qrecv_broadcast_data_len == 0) {
                    rfu_state = RFU_COMM;
                }

                switch (rfu_cmd) {
                case 0x9d:
                case 0x9e:
                    rfu_buf = rfu_masterdata[rfu_counter++];
                    break;

                case 0xb6:
                case 0xa6:
                    rfu_buf = rfu_masterdata[rfu_counter++];
                    break;

                case 0x91: //signal strength
                    rfu_buf = rfu_masterdata[rfu_counter++];
                    break;

                case 0xb3: //rejoin error code?
                case 0x94: //last error code? //it seems like the game doesn't care about this value
                case 0x93: //last error code? //it seems like the game doesn't care about this value
                    rfu_buf = rfu_masterdata[rfu_counter++];
                    break;

                case 0xa0:
                    //max id value? Encryption key or Station Mode? (0xFBD9/0xDEAD=Access Point mode?)
                    //high word 0 = a success indication?
                    rfu_buf = rfu_masterdata[rfu_counter++];
                    break;
                case 0xa1:
                    //max id value? the same with 0xa0 cmd?
                    //high word 0 = a success indication?
                    rfu_buf = rfu_masterdata[rfu_counter++];
                    break;

                case 0x9a:
                    rfu_buf = rfu_masterdata[rfu_counter++];
                    break;

                default: //unknown data (should use 0 or -1 as default), usually returning 0 might cause the game to think there is something wrong with the connection (ie. 0x11/0x13 cmd)
                    //0x0173 //not 0x0000 as default?
                    //0x0000
                    //rfu_buf = 0xffffffff; //rfu_masterdata[rfu_counter++];
                    rfu_buf = rfu_masterdata[rfu_counter++];
                    break;
                }
                break;
            }
            transfer_direction = RECEIVING;

            PrevVAL = value;
            PrevDAT = CurDAT;
            PrevCOM = CurCOM;
        }

        if (rfu_polarity)
            value ^= 4; // sometimes it's the other way around
        // fallthrough
    default:
        UPDATE_REG(COMM_SIOCNT, value);
        return;
    }
}

// How long, in emulated cycles, the adapter has been holding the transfer
// in flight for data from the peer (see LinkRFUUpdateSocket).
int rfu_socket_waited = 0;

// The longest it holds one: a frame for a reply to the game's own data
// (as UpdateRFUIPC waits 16 ms), and as good as none for a bare wait.
static constexpr int RFU_SOCKET_REPLY_WAIT = 280896;
static constexpr int RFU_SOCKET_DATA_WAIT = 16780;

bool LinkRFUUpdateSocket()
{
    if (rfu_enabled) {
        if (transfer_direction == RECEIVING && rfu_transfer_end <= 0) {
            if (rfu_waiting) {
                if (rfu_state != RFU_INIT) {
                    if (rfu_cmd == 0x24 || rfu_cmd == 0x25 || rfu_cmd == 0x35) {
                        if (rfu_data.rfu_q[linkid] < 2 || rfu_qsend > 1) {
                            rfu_cansend = true;
                            rfu_data.rfu_q[linkid] = 0;
                            rfu_data.rfu_qid[linkid] = 0;
                        }
                        rfu_buf = 0x80000000;
                    } else {
                        // A wait for the peer's data (the second half of
                        // 0x25 and 0x27, or a receive after non-important
                        // data): the adapter answers when the data is in,
                        // as the IPC path does (LinkRFUUpdate). Answering
                        // at once had the game poll a receive that found
                        // nothing, every time, as the peer's reply was
                        // still on its way: it resent its data and never
                        // got past the session's first exchange. The
                        // transfer stays in flight while the exchanges
                        // with the peer go on (UpdateRFUSocket), up to a
                        // limit, after which the game gets the answer it
                        // got before and retries.
                        const bool reply = rfu_cmd == 0xa5 || rfu_cmd == 0xb5
                            || rfu_cmd == 0x11 || rfu_cmd == 0x1a || rfu_cmd == 0x26;
                        const bool bare = rfu_cmd == 0xa7 || rfu_cmd == 0xb7;
                        const int limit = reply ? RFU_SOCKET_REPLY_WAIT
                                                : bare ? RFU_SOCKET_DATA_WAIT : 0;
                        if (rfu_socket_waited < limit
                            && rfu_data.rfu_signal[linkid]
                            && rfu_data.rfu_listfront[linkid] == rfu_data.rfu_listback[linkid])
                            return false;
                        rfu_socket_waited = 0;
                        if (rfu_cmd == 0xa5 || rfu_cmd == 0xa7 || rfu_cmd == 0xb5 || rfu_cmd == 0xb7 || rfu_cmd == 0xee)
                            rfu_polarity = 1;
                        if (rfu_cmd == 0xa5 || rfu_cmd == 0xa7)
                            rfu_cmd = 0x28;
                        else if (rfu_cmd == 0xb5 || rfu_cmd == 0xb7)
                            rfu_cmd = 0x36;

                        if (READ32LE(&LinkIoMem()[COMM_SIODATA32_L]) == 0x80000000)
                            rfu_buf = 0x99660000 | (rfu_qrecv_broadcast_data_len << 8) | rfu_cmd;
                        else
                            rfu_buf = 0x80000000;
                    }
                    rfu_waiting = false;
                    rfu_socket_waited = 0;
                }
            }
            UPDATE_REG(COMM_SIODATA32_L, (uint16_t)rfu_buf);
            UPDATE_REG(COMM_SIODATA32_H, rfu_buf >> 16);
        }
    }
    return true;
}

void UpdateRFUSocket(int ticks)
{
    if (rfu_waiting && transfer_direction == RECEIVING && rfu_transfer_end <= 0)
        rfu_socket_waited += ticks;

    // Age the in-flight transfer like the IPC path does (UpdateRFUIPC);
    // without this a started exchange only completed when the broadcast
    // timer below happened to zero rfu_transfer_end, up to 3000 ticks
    // late. The RFU library polls the start bit with a short timeout,
    // reads SIODATA32 before the reply is committed, fails its login
    // validation and restarts the NINTENDO handshake forever.
    rfu_transfer_end -= ticks;

    if (rollback_rfu_) {
        // The rollback link's exchanges, at its own time.
        if (rollback_rfu_->Update(ticks))
            linktime = 0;
        rfu_last_broadcast_time = 0;
    } else {
        rfu_last_broadcast_time -= ticks;
    }

    if (rfu_last_broadcast_time < 0) {
        if (linkid == 0) {
            linktime = 0;
            rfu_server.Recv(); // recv broadcast data
            (void)rfu_server.Send(); // send broadcast data
        } else {
            (void)rfu_client.Send(); // send broadcast data
            rfu_client.Recv(); // recv broadcast data
        }
        {
            const int max_clients = MAX_CLIENTS > 5 ? 5 : MAX_CLIENTS;
            for (int i = 0; i < max_clients; i++) {
                if (i != linkid) {
                    rfu_data.rfu_listback[i] = 0; // Flush the queue
                }
            }
        }
        // (rfu_transfer_end is aged by ticks above; historically it was
        // only zeroed here, which made every SIO exchange complete at the
        // whim of this 3000-tick broadcast timer instead of after the
        // 256/2048-tick transfer the game's RFU library expects.)

        if (rfu_last_broadcast_time < 0)
            rfu_last_broadcast_time = 3000;
        //rfu_last_broadcast_time = 5600; // Upper physical limit of 5600? 3000 packets/sec
    }

    if (rfu_enabled) {
        if (LinkRFUUpdateSocket()) {
            if (transfer_direction == RECEIVING && rfu_transfer_end <= 0) {
                transfer_direction = SENDING;
                uint16_t value = READ16LE(&LinkIoMem()[COMM_SIOCNT]);
                RfuTrace("sock st=%d  in=%08X cnt=%04X cmd=%02X pol=%d done",
                    rfu_state, READ32LE(&LinkIoMem()[COMM_SIODATA32_L]), value,
                    rfu_cmd, rfu_polarity);
                if (value & SIO_IRQ_ENABLE) {
                    g_linkGBA->CPURaiseSioIRQ();
                }

                //if (rfu_polarity) value ^= 4;
                value &= ~SIO_TRANS_FLAG_RECV_ENABLE;
                value |= (value & 1) << 2; //this will automatically set the correct polarity, even w/o rfu_polarity since the game will be the one who change the polarity instead of the adapter

                UPDATE_REG(COMM_SIOCNT, (value & ~SIO_TRANS_START) | SIO_TRANS_FLAG_SEND_DISABLE); //Start bit.7 reset, SO bit.3 set automatically upon transfer completion?
            }
            return;
        }
    }
}

void gbInitLink()
{
    if (GetLinkMode() == LINK_GAMEBOY_IPC) {
        gbInitLinkIPC();
    } else {
        gb_flags.waiting = false;
        gb_flags.first_time = true;
    }
}

uint8_t gbStartLink(uint8_t b) //used on internal clock
{
    // A dropped peer detected on the previous byte defers its close to here
    // (the GB serial path does not run LinkUpdate); perform it before we
    // touch the sockets again.
    ProcessDeferredLinkClose();

    uint8_t dat = 0xff; //master (w/ internal clock) will gets 0xff if slave is turned off (or not ready yet also?)
    //if(linkid) return 0xff; //b; //Slave shouldn't be sending from here
    //int gbSerialOn = (gbMemory[0xff02] & 0x80); //not needed?
    gba_link_enabled = true; //(gbMemory[0xff02]!=0); //not needed?
    rfu_enabled = false;

    if (!gba_link_enabled)
        return 0xff;

    //Single Computer
    gb_exchange_answered = false;
    if (GetLinkMode() == LINK_GAMEBOY_IPC) {
        dat = gbStartLinkIPC(b);
    } else if (GetLinkMode() == LINK_GAMEBOY_SOCKET) {
        if (lanlink.numslaves == 1) {
            gb_exchange_answered = GBLinkExchange(b, linktimeout, &dat);
            GBTransferDone();
            gb_link.prev_req_valid = false;

            gb_flags.waiting = false;
            gb_flags.first_time = true;
            if (dat != 0xff /*||b==0x00||dat==0x00*/)
                gb_flags.first_time = false;
        }
    }
    LinkObserveGB(LINK_OBSERVED_GB_EXCHANGE, b, dat, gb_exchange_answered);
    return dat;
}

uint16_t gbLinkUpdate(uint8_t b, int gbSerialOn) //used on external clock
{
    ProcessDeferredLinkClose();

    uint8_t dat = b; //0xff; //slave (w/ external clocks) won't be getting 0xff if master turned off
    uint8_t recvd = 0;

    gba_link_enabled = true; //(gbMemory[0xff02]!=0);
    rfu_enabled = false;

    if (gbSerialOn) {
        if (gba_link_enabled) {
            //Single Computer
            if (GetLinkMode() == LINK_GAMEBOY_IPC) {
                const uint16_t r = gbLinkUpdateIPC(b, gbSerialOn);
                if (r & 1)
                    LinkObserveGB(LINK_OBSERVED_GB_RECEIVE, b,
                        (uint8_t)(r >> 8), true);
                return r;
            } else if (GetLinkMode() == LINK_GAMEBOY_SOCKET) {
                if (lanlink.numslaves == 1) {
                    recvd = GBLinkListen(b, &dat) ? 1 : 0;
                    gb_flags.waiting = !recvd;
                }
            }
	}
        if (dat == 0xff /*||dat==0x00||b==0x00*/) //dat==0xff||dat==0x00
            gb_flags.first_time = true;
    }
    if (recvd)
        LinkObserveGB(LINK_OBSERVED_GB_RECEIVE, b, dat, true);
    return ((dat << 8) | (recvd & (uint8_t)0xff));
}

// Undo a partially-completed InitIPC. release_slot says the shared topology
// already records our slot claim and must be rolled back; that path takes
// the structural lock, so callers must NOT hold a LinkMemGuard when passing
// release_slot = true. The creator tears the whole session down (it is the
// only member); a joiner only detaches.
void AbortIPCInit(VBAM_MAYBE_UNUSED bool firstone, bool release_slot)
{
    if (release_slot && linkmem != NULL) {
        LinkMemGuard guard(this);
        int f = linkmem->linkflags & ~(1 << vbaid);
        linkmem->linkflags = (uint8_t)f;
        int highest = 0;
        for (int i = 0; i < 4; i++)
            if (f & (1 << i))
                highest = i + 1;
        linkmem->numgbas = (uint8_t)highest;
    }
    LinkAliveRelease();
#if (defined __WIN32__ || defined _WIN32)
    for (int i = 0; i < 4; i++) {
        if (linksync[i] != NULL) {
            CloseHandle(linksync[i]);
            linksync[i] = NULL;
        }
        if (link_doorbell[i] != NULL) {
            CloseHandle(link_doorbell[i]);
            link_doorbell[i] = NULL;
        }
    }
    if (linkmem_lock != NULL) {
        CloseHandle(linkmem_lock);
        linkmem_lock = NULL;
    }
    if (linkmem != NULL) {
        UnmapViewOfFile(linkmem);
        linkmem = NULL;
    }
    if (mmf != NULL) {
        CloseHandle(mmf);
        mmf = NULL;
    }
#elif defined(VBAM_LINK_FILE_SHM)
    // Everything lives in the shared mapping; there is nothing to close
    // per-object, and LinkFileShmClose() handles last-out cleanup.
    for (int i = 0; i < 4; i++)
        linksync[i] = NULL;
    linkmem_lock = LINK_SEM_FAILED;
    if (linkmem != NULL) {
        linkmem = NULL;
        LinkFileShmClose();
    }
#elif defined(VBAM_LINK_NO_IPC)
    // InitIPC() never opens anything here.
    for (int i = 0; i < 4; i++) {
        linksync[i] = NULL;
        link_doorbell[i] = NULL;
    }
    link_doorbell_self = -1;
    linkmem_lock = LINK_SEM_FAILED;
    linkmem = NULL;
#else
    for (int i = 0; i < 4; i++) {
        if (linksync[i] != NULL && linksync[i] != LINK_SEM_FAILED) {
            sem_close(linksync[i]);
            if (firstone)
                sem_unlink(LinkSemName(i).c_str());
        }
        linksync[i] = NULL;
        if (link_doorbell[i] != NULL && link_doorbell[i] != LINK_SEM_FAILED) {
            sem_close(link_doorbell[i]);
            if (firstone)
                sem_unlink(LinkDoorbellName(i).c_str());
        }
        link_doorbell[i] = NULL;
    }
    link_doorbell_self = -1;
    if (linkmem_lock != LINK_SEM_FAILED) {
        sem_close(linkmem_lock);
        if (firstone)
            sem_unlink(LinkLockSemName().c_str());
        linkmem_lock = LINK_SEM_FAILED;
    }
    if (linkmem != NULL) {
        munmap(linkmem, sizeof(LINKDATA));
        linkmem = NULL;
    }
    if (mmf >= 0) {
        close(mmf);
        mmf = -1;
    }
    if (firstone)
        shm_unlink(LinkShmName().c_str());
    if (link_liveness_fd >= 0) {
        close(link_liveness_fd);
        link_liveness_fd = -1;
    }
#endif
    vbaid = 0;
    linkid = 0;
}

ConnectionState InitIPC()
{
    vbaid = 0;
    linkid = 0;

#if defined(VBAM_LINK_NO_IPC)
    systemMessage(0, N_("The same-machine (IPC) link is not available on this system. Use a network link instead."));
    return LINK_ERROR;
#else

#if (defined __WIN32__ || defined _WIN32)
    // Serialize the whole of role selection and object creation against
    // other instances, as the POSIX backend's .init lock does (see
    // LinkInitLock).
    LinkInitLock init_lock(LinkInitLockName());

    if ((mmf = CreateFileMappingA(INVALID_HANDLE_VALUE, NULL, PAGE_READWRITE, 0, sizeof(LINKDATA), LinkShmName().c_str())) == NULL) {
        systemMessage(0, N_("Error creating file mapping"));
        return LINK_ERROR;
    }

    if (GetLastError() == ERROR_ALREADY_EXISTS)
        vbaid = 1;
    else
        vbaid = 0;

    if ((linkmem = (LINKDATA*)MapViewOfFile(mmf, FILE_MAP_WRITE, 0, 0, sizeof(LINKDATA))) == NULL) {
        CloseHandle(mmf);
        mmf = NULL;
        systemMessage(0, N_("Error mapping file"));
        return LINK_ERROR;
    }
#elif defined(VBAM_LINK_FILE_SHM)
    if (!LinkFileShmOpen()) {
        systemMessage(0, N_("Error creating file mapping"));
        return LINK_ERROR;
    }
    // Same role split as the liveness probe below: the creator is machine
    // 0, everyone else searches for a free slot further down.
    vbaid = link_file_shm_created ? 0 : 1;
    linkmem = &link_file_shm->data;
#else
    // Serialize the whole of role selection + segment creation against
    // other instances (CloseIPC's last-one-out probe takes it too). A
    // joiner therefore never sees a half-initialized segment, and two
    // simultaneous starters cannot both become machine 0.
    LinkInitLock init_lock(LinkLockFilePath(".init"));

    const std::string shm_name = LinkShmName();
    bool posix_creator = false;
    link_liveness_fd = open(LinkLockFilePath(".flock").c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0666);
    if (link_liveness_fd >= 0 && init_lock.held()) {
        fchmod(link_liveness_fd, 0666);
        // Nobody holding the liveness lock means no instance is attached,
        // so any existing shm/semaphores are a crashed run's leftovers
        // (they persist until reboot on macOS). Sweep them and start a
        // fresh session rather than joining a corpse.
        posix_creator = (flock(link_liveness_fd, LOCK_EX | LOCK_NB) == 0);
        if (posix_creator) {
            shm_unlink(shm_name.c_str());
            for (int i = 0; i < 4; i++) {
                sem_unlink(LinkSemName(i).c_str());
                sem_unlink(LinkDoorbellName(i).c_str());
            }
            sem_unlink(LinkLockSemName().c_str());
        }
        mmf = shm_open(shm_name.c_str(), posix_creator ? (O_RDWR | O_CREAT | O_EXCL) : O_RDWR, 0777);
    } else {
        // Degraded fallback (no usable lock file): the historical O_EXCL
        // role heuristic, without stale-crash recovery.
        if (link_liveness_fd >= 0) {
            close(link_liveness_fd);
            link_liveness_fd = -1;
        }
        if ((mmf = shm_open(shm_name.c_str(), O_RDWR | O_CREAT | O_EXCL, 0777)) >= 0)
            posix_creator = true;
        else
            mmf = shm_open(shm_name.c_str(), O_RDWR, 0);
    }
    vbaid = posix_creator ? 0 : 1;
    // Only the creator may size the segment; on macOS a second ftruncate
    // on an already-sized shm object fails with EINVAL.
    if (mmf < 0 || (posix_creator && ftruncate(mmf, sizeof(LINKDATA)) < 0)
        || (linkmem = (LINKDATA*)mmap(NULL, sizeof(LINKDATA), PROT_READ | PROT_WRITE, MAP_SHARED, mmf, 0)) == MAP_FAILED) {
        linkmem = NULL;
        AbortIPCInit(posix_creator, false);
        systemMessage(0, N_("Error creating file mapping"));
        return LINK_ERROR;
    }
    if (posix_creator)
        memset(linkmem, 0, sizeof(LINKDATA));
#endif

    // get lowest-numbered available machine slot
    bool firstone = !vbaid;

    // Create/open the structural lock before touching the shared topology.
    // The creator initializes it unlocked (count 1); late joiners open it,
    // retrying briefly because the creator may not have created it yet
    // (only possible in the degraded no-lock-file fallback; under the
    // .init fence the creator finished before any joiner got here).
#if (defined __WIN32__ || defined _WIN32)
    linkmem_lock = firstone
        ? CreateSemaphoreA(NULL, 1, 1, LinkLockSemName().c_str())
        : OpenSemaphoreA(SEMAPHORE_ALL_ACCESS, false, LinkLockSemName().c_str());
    for (int tries = 0; linkmem_lock == NULL && !firstone && tries < 100; tries++) {
        Sleep(2);
        linkmem_lock = OpenSemaphoreA(SEMAPHORE_ALL_ACCESS, false, LinkLockSemName().c_str());
    }
#elif defined(VBAM_LINK_FILE_SHM)
    // Lives in the shared mapping; the creator initialized it to count 1
    // before publishing the segment, so it is ready for everyone.
    linkmem_lock = &link_file_shm->lock;
#else
    if (firstone)
        sem_unlink(LinkLockSemName().c_str()); // drop any stale lock from a crashed run
    linkmem_lock = sem_open(LinkLockSemName().c_str(), firstone ? (O_CREAT | O_EXCL) : 0, 0777, 1);
    for (int tries = 0; linkmem_lock == LINK_SEM_FAILED && !firstone && tries < 100; tries++) {
        struct timespec ts = { 0, 2000000 }; // 2 ms
        nanosleep(&ts, NULL);
        linkmem_lock = sem_open(LinkLockSemName().c_str(), 0, 0777, 1);
    }
#endif

    {
        // Slot allocation is a read-modify-write on the shared topology
        // (numgbas/linkflags); serialize it so two instances starting at
        // the same time cannot claim the same vbaid. (Old FIXME here.)
        LinkMemGuard guard(this);
        if (firstone) {
#if defined(VBAM_LINK_FILE_SHM)
            // Done in LinkFileShmOpen(), and a joiner may already have taken
            // slot 1 since: starting over here would drop it.
#else
            LinkTopologyInit(linkmem);
#endif
        } else {
            int n = linkmem->numgbas;
            int f = linkmem->linkflags;
            for (int i = 0; i <= n; i++)
                if (!(f & (1 << i))) {
                    vbaid = i;
                    break;
                }
            if (vbaid == 4) {
                // Release the structural lock by hand before AbortIPCInit
                // closes it; the guard's destructor then finds it gone and
                // does nothing.
                LinkMemUnlock(guard.held());
                AbortIPCInit(firstone, false);
                systemMessage(0, N_("5 or more GBAs not supported."));
                return LINK_ERROR;
            }
            if (vbaid == n)
                linkmem->numgbas = (uint8_t)(n + 1);
            linkmem->linkflags = (uint8_t)(f | (1 << vbaid));
            // Don't inherit a previous occupant's published GP pin state.
            linkmem->gp_rcnt[vbaid] = 0;
            // Join the CPU-rate lockstep in sync with the incumbents: a
            // fresh clock of 0 would read as "hours behind", making every
            // running peer stall against us (or us free-run against them).
            uint32_t max_clock = 0;
            for (int i = 0; i < 4; i++)
                if (i != vbaid && (f & (1 << i))
                    && (int32_t)(linkmem->core_clock[i] - max_clock) > 0)
                    max_clock = linkmem->core_clock[i];
            linkmem->core_clock[vbaid] = max_clock;
            normal_taken = linkmem->normal_count;
        }
    }
    linkid = (uint16_t)vbaid;
    link_doorbell_self = (int)linkid;
    // Publish our per-slot liveness token before any peer could start
    // waiting on us (see LinkPeerAlive).
    LinkAliveAcquire(vbaid);
    GpResetState();

    // The cable's GB serial path is strictly 2-player: it indexes linkcmd/linkdata/
    // linksync with 1 - linkid, so a third instance would index [-1].
    if (linkDriver != NULL && linkDriver->mode == LINK_GAMEBOY_IPC && vbaid > 1 && !gb_adapter_) {
        AbortIPCInit(firstone, true);
        systemMessage(0, N_("The GB link supports only 2 players."));
        return LINK_ERROR;
    }

#if defined(VBAM_LINK_FILE_SHM)
    // The handshake semaphores are part of the shared mapping; there is
    // nothing to open, and no stale named object to clean up.
    for (int i = 0; i < 4; i++) {
        linksync[i] = &link_file_shm->sync[i];
#if defined(__APPLE__)
        // Same best-effort transfer-start doorbell the named-object
        // backends have, just living in the mapping.
        link_doorbell[i] = &link_file_shm->doorbell[i];
#else
        // Not wired on Android (never exercised there); the throttle keeps
        // its blind nap.
        link_doorbell[i] = NULL;
#endif
    }
#else
    for (int i = 0; i < 4; i++) {
#if (defined __WIN32__ || defined _WIN32)
        linksync[i] = firstone ? CreateSemaphoreA(NULL, 0, 4, LinkSemName(i).c_str())
                               : OpenSemaphoreA(SEMAPHORE_ALL_ACCESS, false, LinkSemName(i).c_str());
        if (linksync[i] == NULL) {
            AbortIPCInit(firstone, !firstone);
            systemMessage(0, N_("Error opening event"));
            return LINK_ERROR;
        }
        // Best-effort doorbell: on failure the throttle falls back to the
        // blind nap, nothing else depends on it.
        link_doorbell[i] = firstone ? CreateSemaphoreA(NULL, 0, 16, LinkDoorbellName(i).c_str())
                                    : OpenSemaphoreA(SEMAPHORE_ALL_ACCESS, false, LinkDoorbellName(i).c_str());
#else
        if (firstone) {
            // remove any stale semaphore left over from a crashed instance
            // (redundant after the liveness sweep; still needed in the
            // degraded no-lock-file fallback)
            sem_unlink(LinkSemName(i).c_str());
            sem_unlink(LinkDoorbellName(i).c_str());
        }
        if ((linksync[i] = sem_open(LinkSemName(i).c_str(),
                 firstone ? O_CREAT | O_EXCL : 0,
                 0777, 0))
            == LINK_SEM_FAILED) {
            linksync[i] = NULL;
            AbortIPCInit(firstone, !firstone);
            systemMessage(0, N_("Error opening event"));
            return LINK_ERROR;
        }
        // Best-effort doorbell: on failure the throttle falls back to the
        // blind nap, nothing else depends on it.
        if ((link_doorbell[i] = sem_open(LinkDoorbellName(i).c_str(),
                 firstone ? O_CREAT | O_EXCL : 0,
                 0777, 0))
            == LINK_SEM_FAILED)
            link_doorbell[i] = NULL;
#endif
    }
#endif  // defined(VBAM_LINK_FILE_SHM)

#if !(defined __WIN32__ || defined _WIN32) && !defined(VBAM_LINK_FILE_SHM)
    // Hold the session-long shared liveness lock. The creator converts its
    // exclusive probe lock; safe under the init lock, since no other
    // instance can be probing right now.
    if (link_liveness_fd >= 0)
        flock(link_liveness_fd, LOCK_SH);
#endif

    // On the Four Player Adapter from now on, not from the first tick: players
    // who are all linked before any game runs then start at the same packet.
    if (gb_adapter_ && linkDriver && linkDriver->mode == LINK_GAMEBOY_IPC)
        GbAdapterJoin();
    return LINK_OK;
#endif  // defined(VBAM_LINK_NO_IPC)
}

void StartNormalIPC(uint8_t mode)
{
    if (linkmem->numgbas <= 1)
        return;
    if (linktime < 0)
        linktime = 0;
    NormalTransfer& t = linkmem->normal[linkmem->normal_count % kNormalTransfers];
    t.gap = linktime;
    t.word = g_linkGBA->CPUNormalWord((mode & link_normal::k32Bits) != 0);
    t.mode = mode;
    CableTrace("ipc[%d] normal start #%u data=%08x mode=%d gap=%d", linkid,
        (unsigned)linkmem->normal_count, t.word, mode, t.gap);
    std::atomic_thread_fence(std::memory_order_seq_cst);
    linkmem->normal_count = linkmem->normal_count + 1;
    linktime = 0;
    KeepIpcHot();
}

// The IPC link is in use: UpdateCableIPC() keeps the games in step.
void KeepIpcHot()
{
    last_hot_own_clock = linkmem->core_clock[linkid];
    hot_ever_transferred = true;
}

// The slave's side of the master's normal mode transfers.
void UpdateNormalIPC()
{
    if (!normal_busy) {
        const uint32_t count = linkmem->normal_count;
        if (normal_taken == count)
            return;
        std::atomic_thread_fence(std::memory_order_seq_cst);
        if (count - normal_taken > kNormalTransfers)
            normal_taken = count - kNormalTransfers; // the rest is gone
        const NormalTransfer t = linkmem->normal[normal_taken % kNormalTransfers];
        if (linktime < 0 || t.gap - linktime > kMaxLinkClockLagTicks)
            linktime = t.gap;
        if (linktime < t.gap)
            return;
        // As in UpdateNormalSocket().
        linktime = std::min<int32_t>(linktime - t.gap, kNormalCarryTicks);
        normal_word = t.word;
        normal_mode = t.mode;
        normal_taken++;
        normal_busy = true;
        KeepIpcHot();
    }
    if (linktime < link_normal::Ticks(normal_mode))
        return;
    NormalArrived();
    normal_busy = false;
}

// Whether this slave has taken the normal mode transfers that the master
// started before its last multiplayer one.
bool NormalCaughtUp() const
{
    return !normal_busy && (int32_t)(normal_taken - linkmem->normal_before) >= 0;
}

void StartCableIPC(uint16_t value)
{
    switch (GetSIOMode(value, READ16LE(&LinkIoMem()[COMM_RCNT]))) {
    case MULTIPLAYER: {
        if (linkmem->numgbas <= 1) {
        // No session peer: nothing is attached, so this is the bare
        // console. Registers take the stand-alone hardware masking, and
        // a lone master's Multi transfer never completes -- SD reads low
        // with no other unit driving it, so the start bit stays busy and
        // no serial IRQ fires (the suite's Multi timing tests
        // encode exactly this as their bare-hardware timeout).
        g_linkGBA->SioStandaloneSiocntWrite(value);
        break;
        }
        bool start = (value & 0x80) && !linkid && !transfer_direction;
        // clear start, seqno, si (RO on slave, start = pulse on master)
        value &= 0xff4b;
        // get current si.  This way, on slaves, it is low during xfer
        if (linkid) {
            if (!transfer_direction)
                value |= 4;
            else
                value |= READ16LE(&LinkIoMem()[COMM_SIOCNT]) & 4;
        }
        if (start) {
            // Reading the topology (numgbas/linkflags) to pick trgbas and
            // then publishing numtransfers/lastlinktime is a read-modify-
            // write shared with joining/leaving instances; serialize it.
            // The linksync drain below uses a zero timeout (non-blocking),
            // so the lock is never held across a blocking wait.
            LinkMemGuard guard(this);
            if (linkmem->numgbas > 1) {
                // find first active attached GBA
                // doing this first reduces the potential
                // race window size for new connections
                int n = linkmem->numgbas + 1;
                int f = linkmem->linkflags;
                int m;
                do {
                    n--;
                    m = (1 << n) - 1;
                } while ((f & m) != m);
                linkmem->trgbas = (uint8_t)n;

                // before starting xfer, make pathetic attempt
                // at clearing out any previous stuck xfer
                // this will fail if a slave was stuck for
                // too long
                for (int i = 0; i < 4; i++)
                    while (WaitForSingleObject(linksync[i], 0) != WAIT_TIMEOUT)
                        ;

                // transmit first value
                linkmem->linkcmd[0] = ('M' << 8) + (value & 3);
                linkmem->linkdata[0] = READ16LE(&LinkIoMem()[COMM_SIODATA8]);

                linkmem->normal_before = linkmem->normal_count;

                // start up slaves & sync clocks
                numtransfers = linkmem->numtransfers;
                if (numtransfers != 0)
                    linkmem->lastlinktime = linktime;
                else
                    linkmem->lastlinktime = 0;

                if ((++numtransfers) == 0)
                    linkmem->numtransfers = 2;
                else
                    linkmem->numtransfers = numtransfers;

                // Ring every live peer's doorbell: a peer napping in the
                // ahead-throttle wakes immediately instead of discovering
                // the new transfer at its next nap boundary.
                for (int i = 0; i < 4; i++) {
                    if (i == (int)linkid || !(linkmem->linkflags & (1 << i)))
                        continue;
                    if (link_doorbell[i] != NULL)
#if (defined __WIN32__ || defined _WIN32)
                        ReleaseSemaphore(link_doorbell[i], 1, NULL);
#else
                        link_sem_post(link_doorbell[i]);
#endif
                }

                transfer_direction = 1;
                linktime = 0;
                tspeed = value & 3;
                WRITE32LE(&LinkIoMem()[COMM_SIOMULTI0], 0xffffffff);
                WRITE32LE(&LinkIoMem()[COMM_SIOMULTI2], 0xffffffff);
                value &= ~0x40;
                CableTrace("ipc[%d] start #%u data=%04x speed=%d trgbas=%d lastlinktime=%d",
                    linkid, (unsigned)numtransfers, linkmem->linkdata[0], tspeed,
                    linkmem->trgbas, linkmem->lastlinktime);
            } else {
                // No partner in the session. Real hardware still clocks a
                // lone master's transfer out: its own word shows up in
                // SIOMULTI0, the absent slots read back 0xffff, the error
                // bit is set (SI stays high with no slaves), and the
                // completion IRQ fires when the transfer time elapses.
                // Setting only the error bit here left a game that starts
                // a probe transfer and IntrWaits on the serial IRQ hanging
                // at a white screen until a second instance appeared.
                UPDATE_REG(COMM_SIOMULTI0, READ16LE(&LinkIoMem()[COMM_SIODATA8]));
                UPDATE_REG(COMM_SIOMULTI1, 0xffff);
                WRITE32LE(&LinkIoMem()[COMM_SIOMULTI2], 0xffffffff);
                value |= 0x40; // comm error: no slaves attached
                value |= 0x80; // busy until the scheduled completion
                CableTrace("ipc[%d] lone-master start data=%04x", linkid,
                    READ16LE(&LinkIoMem()[COMM_SIODATA8]));
                g_linkGBA->CPUScheduleSioCompletion(trtimedata[0][value & 3]);
            }
        }
        value |= (transfer_direction != 0) << 7;
        value |= (linkid && !transfer_direction ? 0xc : 8); // set SD (high), SI (low on master)
        value |= linkid << 4; // set seq
        UPDATE_REG(COMM_SIOCNT, value);
        if (linkid)
            // SC low -> transfer in progress
            // not sure why SO is low
            UPDATE_REG(COMM_RCNT, transfer_direction ? 6 : 7);
        else
            // SI is always low on master
            // SO, SC always low during transfer
            // not sure why SO low otherwise
            UPDATE_REG(COMM_RCNT, transfer_direction ? 2 : 3);
        break;
    }
    case NORMAL8:
    case NORMAL32:
        if (StartsNormal(value))
            StartNormalIPC(link_normal::Mode(value));
        // The master's own side of the transfer is as without a cable: the
        // kSchedSio event ends it.
        g_linkGBA->SioStandaloneSiocntWrite(value);
        break;
    case UART:
    default:
        // No cable-driver transfer exists for this mode: behave as a
        // dangling cable (hardware-masked register commit).
        g_linkGBA->SioStandaloneSiocntWrite(value);
        break;
    }
}

// Re-add this instance to the shared topology after it was dropped.
// Guards its own linkflags/numgbas read-modify-write; callers (in
// UpdateCableIPC) must NOT already hold the lock, since it is not
// recursive.
void ReconnectCableIPC()
{
    LinkMemGuard guard(this);
    int f = linkmem->linkflags;
    int n = linkmem->numgbas;
    if (f & (1 << linkid)) {
        systemMessage(0, N_("Lost link; reinitialize to reconnect"));
        return;
    }
    linkmem->linkflags |= 1 << linkid;
    if (n < linkid + 1)
        linkmem->numgbas = (uint8_t)(linkid + 1);
    numtransfers = linkmem->numtransfers;
    normal_taken = linkmem->normal_count;
    // Rejoin the CPU-rate lockstep in sync with the peers (see InitIPC).
    uint32_t max_clock = 0;
    for (int i = 0; i < 4; i++)
        if (i != (int)linkid && (f & (1 << i))
            && (int32_t)(linkmem->core_clock[i] - max_clock) > 0)
            max_clock = linkmem->core_clock[i];
    linkmem->core_clock[linkid] = max_clock;
    systemScreenMessage(_("Lost link; reconnected"));
}

// The lockstep pacing tolerates kMaxLinkLeadTicks (two frames) of skew, so the
// shared clock does not need per-tick precision. Publishing it on every
// LinkUpdate wrote a single shared cache line (all four core_clock[] slots
// share one line) ~once per emulated tick; on multi-core that line ping-pongs
// between the two instances' cores continuously (write own slot + read peers'
// slots = false + true sharing) and shows up as a large linked framerate drop.
// Keep the clock local and flush only when the peer actually needs it.
uint32_t s_ipc_unpublished_ticks = 0;
static constexpr uint32_t kClockPublishTicks = 1024; // << kMaxLinkLeadTicks; tunable

void UpdateCableIPC(int ticks)
{
    // CPU-rate lockstep. Accumulate our emulated clock locally and only flush
    // it to shared memory when the peer needs our progress: in/entering a
    // transfer, a pending detection, or once we have advanced a meaningful
    // fraction of the two-frame pacing tolerance. Between those the shared
    // cache line stays cold. Runs in every RCNT mode (before the JOY/GP
    // early-outs) so pacing holds across mode probes too.
    s_ipc_unpublished_ticks += (uint32_t)ticks;
    const bool need_publish = transfer_direction
        || linkmem->numtransfers != numtransfers
        || s_ipc_unpublished_ticks >= kClockPublishTicks;
    if (need_publish) {
        linkmem->core_clock[linkid] += s_ipc_unpublished_ticks;
        s_ipc_unpublished_ticks = 0;
        if (transfer_direction)
            KeepIpcHot();
        const uint32_t mine = linkmem->core_clock[linkid];
        // Hot means "a transfer happened within the last kHotWindowTicks of
        // our clock". Two wrap traps matter now that the lead throttle is a
        // hard block instead of a lossy nap: (a) before any transfer,
        // last_hot_own_clock is 0 and a small clock read as hot; (b) a
        // signed window compare wraps negative once the clock difference
        // passes 2^31 (~128 s of never-transferred idle), reading as hot
        // against garbage rebase clocks and producing a phantom multi-
        // minute block. Require a real transfer and compare unsigned.
        const bool link_hot = linkmem->numgbas > 1
            && hot_ever_transferred
            && (uint32_t)(mine - last_hot_own_clock) < (uint32_t)kHotWindowTicks;
        if (link_hot && !link_was_hot) {
            // Cold -> hot: rebase the lead measurement (see hot_base_own).
            hot_base_own = mine;
            for (int i = 0; i < 4; i++)
                hot_base_peer[i] = linkmem->core_clock[i];
        }
        link_was_hot = link_hot;
        // Never throttle while local progress is needed to serve the link: an
        // in-flight transfer (transfer_direction) or one pending detection
        // (numtransfers changed) must be reached at full speed, or the peer's
        // wait for our reply would be starved by our own pacing.
        if (link_hot && !transfer_direction && linkmem->numtransfers == numtransfers
            && (!linkid || normal_taken == linkmem->normal_count)) {
            const int32_t my_progress = (int32_t)(mine - hot_base_own);
            const int f = linkmem->linkflags;
            int32_t worst_lead = 0;
            for (int i = 0; i < 4; i++) {
                if (i == (int)linkid || !(f & (1 << i)))
                    continue;
                const int32_t lead = my_progress
                    - (int32_t)(linkmem->core_clock[i] - hot_base_peer[i]);
                if (lead > worst_lead)
                    worst_lead = lead;
            }
            // Hard pacing: when we are more than the cap ahead of the
            // slowest live peer, BLOCK here -- no emulation at all -- until
            // the lead is back under the cap. A sleep-and-continue nap is
            // the wrong primitive: every quantum still advances the CPU by
            // one event horizon, so a held instance creeps (~64 ticks/ms),
            // and against a paused peer (emulator menu, minimized window)
            // the creep eventually walks the game past its quiet-vblank
            // tolerance into a desync error. Blocking gives zero creep: a
            // paused peer holds us frozen at the cap indefinitely (the
            // synched pause), and it is also the linked turbo lock -- a
            // fast-forwarding instance slams into the cap and is paced to
            // its peer's rate, so linked speed cannot exceed the slower
            // side and its audio pitch stays normal. In normal play the
            // block only consumes the leader's idle slack (it runs again
            // the instant the peer's clock catches up), so there is no
            // boundary-park fps tax. Escapes: a transfer that needs us
            // (numtransfers moved -- the doorbell ring wakes us for it
            // immediately), link teardown, or all peers dead.
            if (worst_lead > kMaxLinkLeadTicks) {
                int dry = 0;
                while (!LinkIsClosing()) {
                    if (link_doorbell_self >= 0
                        && link_doorbell[link_doorbell_self] != NULL) {
                        if (WaitForSingleObject(
                                link_doorbell[link_doorbell_self], 1)
                            != WAIT_TIMEOUT)
                            dry = 0;
                        else
                            ++dry;
                    } else {
#ifdef _WIN32
                        Sleep(1);
#else
                        struct timespec ts;
                        ts.tv_sec = 0;
                        ts.tv_nsec = 1000 * 1000;
                        nanosleep(&ts, NULL);
#endif
                        ++dry;
                    }
                    // A transfer arrived that needs our participation.
                    if (linkmem->numtransfers != numtransfers)
                        break;
                    if (dry && wait_hook)
                        wait_hook();
                    // Recompute the lead against fresh peer clocks.
                    const int f2 = linkmem->linkflags;
                    int32_t lead2 = 0;
                    for (int i = 0; i < 4; i++) {
                        if (i == (int)linkid || !(f2 & (1 << i)))
                            continue;
                        const int32_t l2 = my_progress
                            - (int32_t)(linkmem->core_clock[i] - hot_base_peer[i]);
                        if (l2 > lead2)
                            lead2 = l2;
                    }
                    if (lead2 <= kMaxLinkLeadTicks)
                        break;
                    // Every ~2 s of dry blocking, make sure the peers we
                    // are waiting on still exist.
                    if (dry >= 2048) {
                        dry = 0;
                        bool any_alive = false;
                        for (int i = 0; i < 4; i++) {
                            if (i == (int)linkid || !(f2 & (1 << i)))
                                continue;
                            if (LinkPeerAlive(i))
                                any_alive = true;
                        }
                        if (!any_alive)
                            break;
                    }
                }
            } else
                ahead_throttle_budget_us = kAheadThrottleBudgetUs;
        }
    }

    if (linkid && !transfer_direction)
        UpdateNormalIPC();

    const uint16_t rcnt = READ16LE(&LinkIoMem()[COMM_RCNT]);
    if ((rcnt >> 14) == 3) // JOY mode: pins belong to the JoyBus engine
        return;
    if ((rcnt >> 14) == 2) { // GP mode: GPIO exchange, no transfers
        GpIpcUpdate();
        return;
    }

    // slave startup depends on detecting change in numtransfers
    // and syncing clock with master (after first transfer)
    if (!transfer_direction && linktime < 0) {
        // linktime overflows negative after ~128 s of emulated time with no
        // transfer. This clamp used to be gated on numtransfers != 0, so the
        // overflow went unhandled before a session's FIRST transfer --
        // leaving the start gate below unsatisfiable for the next ~128 s. A
        // game that opens the link minutes into the session (Pokémon at the
        // Cable Club) found a dead cable half the time.
        CableTrace("ipc[%d] idle-overflow reset (linktime<0)", linkid);
        linktime = 0;
        if (numtransfers) {
            // there is a very, very, small chance that this will abort
            // a transfer that was just started
            linkmem->numtransfers = numtransfers = 0;
        }
    }
    // If our clock is impossibly far behind the master's published start
    // time (asymmetric stall: one instance paused or backgrounded, or the
    // overflow clamp above fired on one side only), waiting out the
    // difference just serves dead air while the master blocks on our
    // reply; resync and start immediately instead.
    if (linkid && !transfer_direction && linkmem->numtransfers != numtransfers
        && NormalCaughtUp() && linkmem->lastlinktime - linktime > kMaxLinkClockLagTicks) {
        CableTrace("ipc[%d] clock-lag resync linktime=%d lastlinktime=%d",
            linkid, linktime, linkmem->lastlinktime);
        linktime = linkmem->lastlinktime;
    }
    if (linkid && !transfer_direction && linkmem->numtransfers != numtransfers && NormalCaughtUp()
        && linktime >= linkmem->lastlinktime) {
        numtransfers = linkmem->numtransfers;
        if (!numtransfers)
            return;
        CableTrace("ipc[%d] slave detect #%u linktime=%d lastlinktime=%d trgbas=%d",
            linkid, (unsigned)numtransfers, linktime, linkmem->lastlinktime,
            linkmem->trgbas);

        // if this or any previous machine was dropped, no transfer
        // can take place
        if (linkmem->trgbas <= linkid) {
            transfer_direction = 0;
            numtransfers = 0;
            // if this is the one that was dropped, reconnect
            if (!(linkmem->linkflags & (1 << linkid)))
                ReconnectCableIPC();
            return;
        }

        // sync clock
        if (numtransfers == 1)
            linktime = 0;
        else
            linktime -= linkmem->lastlinktime;
        // Cap the leftover: residue above one transfer slot pre-satisfies
        // every pacing gate below, so a run of pending transfers commits
        // back-to-back with almost no emulated time between serial IRQs --
        // the game's ISR (a few thousand cycles) then misses words, which
        // corrupts block transfers and trips the game's checksum ("link
        // error" mid-trade). The wx GUI's bursty frame pacing builds
        // exactly this residue (observed steady-state ~2 frames); bounding
        // it makes the slave spend the master's inter-transfer gap in its
        // OWN emulated time, the way real hardware does. The socket slave
        // already gets this for free by zeroing linktime at every send.
        // (linkcmd holds this transfer's speed; tspeed is assigned from it
        // a few lines below.)
        if (linktime > trtimedata[0][linkmem->linkcmd[0] & 3])
            linktime = trtimedata[0][linkmem->linkcmd[0] & 3];

        // 'M' (multiplayer start) is the only possible command here.
        tspeed = linkmem->linkcmd[0] & 3;
        transfer_direction = 1;
        ahead_throttle_budget_us = kAheadThrottleBudgetUs;
        cable_absent = !InMultiplayerMode();
        if (!cable_absent) {
            WRITE32LE(&LinkIoMem()[COMM_SIOMULTI0], 0xffffffff);
            WRITE32LE(&LinkIoMem()[COMM_SIOMULTI2], 0xffffffff);
            UPDATE_REG(COMM_SIOCNT, (READ16LE(&LinkIoMem()[COMM_SIOCNT]) & ~0x40) | 0x80);
        }
    }

    if (!transfer_direction)
        return;

    if (transfer_direction <= linkmem->trgbas && linktime >= trtimedata[transfer_direction - 1][tspeed]) {
        // transfer #n -> wait for value n - 1
        if (transfer_direction > 1 && linkid != transfer_direction - 1) {
            // Wait out peer stalls instead of dropping on the first missed
            // linktimeout: a GUI instance can stop emulating indefinitely
            // for completely healthy reasons (occluded window, drag,
            // dialog, backgrounded app), and the old one-shot timeout
            // rewrote the shared topology on the first miss --
            // unrecoverable for the game even though the peer came right
            // back. The wait keeps going for as long as the peer is still
            // a session member (its linkflags bit is set) and its process
            // exists; one that crashed with its flag up is caught by the
            // per-slot liveness probe (see LinkPeerAlive), never by a
            // wall-clock deadline.
            if (!WaitForLinkToken(transfer_direction - 1,
                    (uint8_t)(1 << (transfer_direction - 1)))) {
                CableTrace("ipc[%d] slot-%d wait abandoned, dropping player %d",
                    linkid, transfer_direction, transfer_direction - 1);
                // assume slave has dropped off if timed out
                if (!linkid) {
                    // Dropping a slave rewrites the shared topology
                    // (trgbas/linkflags/numgbas); serialize that RMW.
                    LinkMemGuard guard(this);
                    linkmem->trgbas = (uint8_t)(transfer_direction - 1);
                    int f = linkmem->linkflags;
                    f &= ~(1 << (transfer_direction - 1));
                    linkmem->linkflags = (uint8_t)f;
                    if (f < (1 << transfer_direction) - 1)
                        linkmem->numgbas = (uint8_t)(transfer_direction - 1);
                    char message[30];
                    snprintf(message, sizeof(message), _("Player %d disconnected."), transfer_direction - 1);
                    systemScreenMessage(message);
                }
                transfer_direction = linkmem->trgbas + 1;
                // next cycle, transfer will finish up
                return;
            }
        }
        // now that value is available, store it
        if (!linkid || !cable_absent)
            UPDATE_REG((COMM_SIOMULTI0 - 2) + (transfer_direction << 1), linkmem->linkdata[transfer_direction - 1]);

        // transfer machine's value at start of its transfer cycle
        if (linkid == transfer_direction) {
            // skip if dropped
            if (linkmem->trgbas <= linkid) {
                transfer_direction = 0;
                numtransfers = 0;
                // if this is the one that was dropped, reconnect
                if (!(linkmem->linkflags & (1 << linkid)))
                    ReconnectCableIPC();
                return;
            }
            if (!cable_absent) {
                // SI becomes low
                UPDATE_REG(COMM_SIOCNT, READ16LE(&LinkIoMem()[COMM_SIOCNT]) & ~4);
                UPDATE_REG(COMM_RCNT, 10);
            }
            linkmem->linkdata[linkid] = cable_absent ? 0xffff : READ16LE(&LinkIoMem()[COMM_SIODATA8]);
            CableTrace("ipc[%d] slave latch data=%04x linktime=%d", linkid,
                linkmem->linkdata[linkid], linktime);
            // The waiters this transfer are the trgbas participants minus
            // the sender; posting numgbas - 1 leaks tokens whenever a
            // machine joined or dropped mid-session (numgbas > trgbas),
            // pre-satisfying a rejoining slave's next wait.
            ReleaseSemaphore(linksync[linkid], linkmem->trgbas - 1, NULL);
        }
        if (linkid == transfer_direction - 1 && (!linkid || !cable_absent)) {
            // SO becomes low to begin next trasnfer
            // may need to set DDR as well
            UPDATE_REG(COMM_RCNT, 0x22);
        }

        // next cycle; this is a 1-based transfer counter here, not a
        // SENDING/RECEIVING flag (see the > trgbas completion check below)
        transfer_direction++;
    }

    // trgbas can collapse to 1 after a drop, making transfer_direction 2
    // here; clamp so the lookups below can't index trtimeend[-1].
    int tt = transfer_direction - 3;
    if (tt < 0)
        tt = 0;
    if (transfer_direction > linkmem->trgbas && linktime >= trtimeend[tt][tspeed]) {
        // wait for slaves to finish
        // this keeps unfinished slaves from screwing up last xfer
        // not strictly necessary; may just slow things down
        if (!linkid) {
            for (int i = 2; i < transfer_direction; i++) {
                // Same stall-tolerant wait as the slot wait above: don't
                // reset a healthy session over one transient stall. Any
                // still-flagged slave keeps the wait alive.
                if (!WaitForLinkToken(0,
                        (uint8_t)(linkmem->linkflags & ~1u))) {
                    CableTrace("ipc[%d] completion wait abandoned, resetting comm",
                        linkid);
                    // impossible to determine which slave died
                    // so leave them alone for now
                    systemScreenMessage(_("Unknown slave timed out; resetting comm"));
                    linkmem->numtransfers = numtransfers = 0;
                    break;
                }
            }
        } else if (linkmem->trgbas > linkid)
            // signal master that this slave is finished
            ReleaseSemaphore(linksync[0], 1, NULL);
        linktime -= trtimeend[tt][tspeed];
        transfer_direction = 0;
        if (linkid && cable_absent) {
            LinkObserveCommit();
            return;
        }
        uint16_t value = READ16LE(&LinkIoMem()[COMM_SIOCNT]);
        // SI returns high on SLAVES after the transfer (the previous
        // device's SO idles high); the master's SI pin is hardwired low.
        // This condition used to be inverted (!linkid), which set SI on the
        // master after every transfer -- and Pokémon's per-frame master
        // election (master ⇔ SD=1, SI=0, ID=0) then demoted the master, so
        // no second transfer was ever started: the Cable Club sat on
        // "Please wait." forever after exactly one exchange.
        if (linkid)
            value |= 4;
        else
            value &= ~4;
        UPDATE_REG(COMM_SIOCNT, (value & 0xff0f) | (linkid << 4));
        // SC/SI high after transfer
        UPDATE_REG(COMM_RCNT, linkid ? 15 : 11);
        CableTrace("ipc[%d] commit M0=%04x M1=%04x M2=%04x M3=%04x irq=%d",
            linkid, READ16LE(&LinkIoMem()[COMM_SIOMULTI0]),
            READ16LE(&LinkIoMem()[COMM_SIOMULTI1]),
            READ16LE(&LinkIoMem()[COMM_SIOMULTI2]),
            READ16LE(&LinkIoMem()[COMM_SIOMULTI3]), (value & 0x4000) ? 1 : 0);
        LinkObserveCommit();
        if (value & 0x4000)
            g_linkGBA->CPURaiseSioIRQ();
    }
}

// The GBA wireless RFU (see adapter3.txt)
void StartRFU(uint16_t value)
{
    int siomode = GetSIOMode(value, READ16LE(&LinkIoMem()[COMM_RCNT]));

    if (value)
        rfu_enabled = (siomode == NORMAL32);

    if (((READ16LE(&LinkIoMem()[COMM_SIOCNT]) & 0x5080) == 0x1000) && ((value & 0x5080) == 0x5080)) { //RFU Reset, may also occur before cable link started
        //log("RFU Reset2 : %04X  %04X  %d\n", READ16LE(&g_ioMem[COMM_RCNT]), READ16LE(&g_ioMem[COMM_SIOCNT]), GetTickCount());
        linkmem->rfu_listfront[vbaid] = 0;
        linkmem->rfu_listback[vbaid] = 0;
    }

    if (!rfu_enabled) {
        if ((value & 0x5080) == 0x5080) { //0x5083 //game tried to send wireless command but w/o the adapter
            /*if (value & 8) //Transfer Enable Flag Send (bit.3, 1=Disable Transfer/Not Ready)
			value &= 0xfffb; //Transfer enable flag receive (0=Enable Transfer/Ready, bit.2=bit.3 of otherside)	// A kind of acknowledge procedure
			else //(Bit.3, 0=Enable Transfer/Ready)
			value |= 4; //bit.2=1 (otherside is Not Ready)*/
            if (READ16LE(&LinkIoMem()[COMM_SIOCNT]) & 0x4000) //IRQ Enable
            {
                g_linkGBA->CPURaiseSioIRQ(); //Serial Communication
            }
            value &= 0xff7f; //Start bit.7 reset //may cause the game to retry sending again
            //value |= 0x0008; //SO bit.3 set automatically upon transfer completion
            transfer_direction = 0;
        }
        return;
    }

    linktimeout = 1;

    uint32_t CurCOM = 0, CurDAT = 0;
    // bool rfulogd = (READ16LE(&g_ioMem[COMM_SIOCNT]) != value);

    switch (GetSIOMode(value, READ16LE(&LinkIoMem()[COMM_RCNT]))) {
    case NORMAL8:
        rfu_polarity = 0;
        g_linkGBA->SioStandaloneSiocntWrite(value);
        return;
    case MULTIPLAYER:
    case UART:
        // The wireless adapter does not participate in Multi or UART
        // mode: bare-console stand-alone semantics.
        g_linkGBA->SioStandaloneSiocntWrite(value);
        return;
        break;
    case NORMAL32:
        //don't do anything if previous cmd aren't sent yet, may fix Boktai2 Not Detecting wireless adapter
        if (transfer_direction) {
            UPDATE_REG(COMM_SIOCNT, value);
            return;
        }

        //Moving this to the bottom might prevent Mario Golf Adv from Occasionally Not Detecting wireless adapter
        if (value & 8) //Transfer Enable Flag Send (SO.bit.3, 1=Disable Transfer/Not Ready)
            value &= 0xfffb; //Transfer enable flag receive (0=Enable Transfer/Ready, SI.bit.2=SO.bit.3 of otherside)	// A kind of acknowledge procedure
        else //(SO.Bit.3, 0=Enable Transfer/Ready)
            value |= 4; //SI.bit.2=1 (otherside is Not Ready)

        if ((value & 5) == 1)
            value |= 0x02; //wireless always use 2Mhz speed right? this will fix MarioGolfAdv Not Detecting wireless

        if (value & 0x80) //start/busy bit
        {
            if ((value & 3) == 1)
                rfu_transfer_end = 2048;
            else
                rfu_transfer_end = 256;
            uint16_t siodata_h = READ16LE(&LinkIoMem()[COMM_SIODATA32_H]);
            RfuTrace("ipc st=%d out=%08X cnt=%04X cmd=%02X pol=%d",
                rfu_state, READ32LE(&LinkIoMem()[COMM_SIODATA32_L]), value,
                rfu_cmd, rfu_polarity);
            switch (rfu_state) {
            case RFU_INIT:
                if (READ32LE(&LinkIoMem()[COMM_SIODATA32_L]) == 0xb0bb8001) {
                    rfu_state = RFU_COMM; // end of startup
                    rfu_initialized = true;
                    value &= 0xfffb; //0xff7b; //Bit.2 need to be 0 to indicate a finished initialization to fix MarioGolfAdv from occasionally Not Detecting wireless adapter (prevent it from sending 0x7FFE8001 comm)?
                    rfu_polarity = 0; //not needed?
                }
                rfu_buf = (READ16LE(&LinkIoMem()[COMM_SIODATA32_L]) << 16) | siodata_h;
                break;
            case RFU_COMM:
                CurCOM = READ32LE(&LinkIoMem()[COMM_SIODATA32_L]);
                if (siodata_h == 0x9966) //initialize cmd
                {
                    uint8_t tmpcmd = (uint8_t)CurCOM;
                    if (tmpcmd != 0x10 && tmpcmd != 0x11 && tmpcmd != 0x13 && tmpcmd != 0x14 && tmpcmd != 0x16 && tmpcmd != 0x17 && tmpcmd != 0x19 && tmpcmd != 0x1a && tmpcmd != 0x1b && tmpcmd != 0x1c && tmpcmd != 0x1d && tmpcmd != 0x1e && tmpcmd != 0x1f && tmpcmd != 0x20 && tmpcmd != 0x21 && tmpcmd != 0x24 && tmpcmd != 0x25 && tmpcmd != 0x26 && tmpcmd != 0x27 && tmpcmd != 0x30 && tmpcmd != 0x32 && tmpcmd != 0x33 && tmpcmd != 0x34 && tmpcmd != 0x3d && tmpcmd != 0xa8 && tmpcmd != 0xee) {
                        log("%08X : UnkCMD %08X  %04X  %08X %08X\n", GetTickCount(), CurCOM, PrevVAL, PrevCOM, PrevDAT);
                    }
                    rfu_counter = 0;
                    if ((rfu_qsend2 = rfu_qsend = LinkIoMem()[0x121]) != 0) { //COMM_SIODATA32_L+1, following data [to send]
                        rfu_state = RFU_SEND;
                    }
                    if (LinkIoMem()[COMM_SIODATA32_L] == 0xee) { //0xee cmd shouldn't override previous cmd
                        rfu_lastcmd = rfu_cmd2;
                        rfu_cmd2 = LinkIoMem()[COMM_SIODATA32_L];
                        //rfu_polarity = 0; //when polarity back to normal the game can initiate a new cmd even when 0xee hasn't been finalized, but it looks improper isn't?
                    } else {
                        rfu_lastcmd = rfu_cmd;
                        rfu_cmd = LinkIoMem()[COMM_SIODATA32_L];
                        rfu_cmd2 = 0;
                        if (rfu_cmd == 0x27 || rfu_cmd == 0x37) {
                            rfu_lastcmd2 = rfu_cmd;
                            rfu_lasttime = GetTickCount();
                        } else if (rfu_cmd == 0x24) { //non-important data shouldn't overwrite important data from 0x25
                            rfu_lastcmd2 = rfu_cmd;
                            rfu_cansend = false;
                            //previous important data need to be received successfully before sending another important data
                            rfu_lasttime = GetTickCount(); //just to mark the last time a data being sent
                            if (!speedhack) {
                                while (linkmem->numgbas >= 2 && linkmem->rfu_q[vbaid] > 1 && vbaid != gbaid && linkmem->rfu_signal[vbaid] && linkmem->rfu_signal[gbaid] && (GetTickCount() - rfu_lasttime) < (uint32_t)linktimeout) {
                                    if (!rfu_ishost)
                                        SetEvent(linksync[gbaid]);
                                    else //unlock other gba, allow other gba to move (sending their data)  //is max value of vbaid=1 ?
                                        for (int j = 0; j < linkmem->numgbas; j++)
                                            if (j != vbaid)
                                                SetEvent(linksync[j]);
                                    WaitForSingleObject(linksync[vbaid], 1); //linktimeout //wait until this gba allowed to move (to prevent both GBAs from using 0x25 at the same time)
                                    ResetEvent(linksync[vbaid]); //lock this gba, don't allow this gba to move (prevent sending another data too fast w/o giving the other side chances to read it)
                                    if (!rfu_ishost && linkmem->rfu_is_host[vbaid]) {
                                        linkmem->rfu_is_host[vbaid] = 0;
                                        break;
                                    } //workaround for a bug where rfu_request failed to reset when GBA act as client
                                }
                            }
                            //SetEvent(linksync[vbaid]); //set again to reduce the lag since it will be waited again during finalization cmd
                            else {
                                if (linkmem->numgbas >= 2 && gbaid != vbaid && linkmem->rfu_q[vbaid] > 1 && linkmem->rfu_signal[vbaid] && linkmem->rfu_signal[gbaid]) {
                                    if (!rfu_ishost)
                                        SetEvent(linksync[gbaid]);
                                    else //unlock other gba, allow other gba to move (sending their data)  //is max value of vbaid=1 ?
                                        for (int j = 0; j < linkmem->numgbas; j++)
                                            if (j != vbaid)
                                                SetEvent(linksync[j]);
                                    WaitForSingleObject(linksync[vbaid], speedhack ? 1 : linktimeout); //wait until this gba allowed to move
                                    ResetEvent(linksync[vbaid]); //lock this gba, don't allow this gba to move (prevent sending another data too fast w/o giving the other side chances to read it)
                                }
                            }
                            if (linkmem->rfu_q[vbaid] < 2) { //can overwrite now
                                rfu_cansend = true;
                                linkmem->rfu_q[vbaid] = 0; //rfu_qsend;
                                linkmem->rfu_qid[vbaid] = 0;
                            } else if (!speedhack)
                                rfu_waiting = true; //don't wait with speedhack
                        } else if (rfu_cmd == 0x25 || rfu_cmd == 0x35) {
                            rfu_lastcmd2 = rfu_cmd;
                            rfu_cansend = false;
                            //previous important data need to be received successfully before sending another important data
                            rfu_lasttime = GetTickCount();
                            if (!speedhack) {
                                //2 players connected
                                while (linkmem->numgbas >= 2 && linkmem->rfu_q[vbaid] > 1 && vbaid != gbaid && linkmem->rfu_signal[vbaid] && linkmem->rfu_signal[gbaid] && (GetTickCount() - rfu_lasttime) < (uint32_t)linktimeout) {
                                    if (!rfu_ishost)
                                        SetEvent(linksync[gbaid]); //unlock other gba, allow other gba to move (sending their data)  //is max value of vbaid=1 ?
                                    else
                                        for (int j = 0; j < linkmem->numgbas; j++)
                                            if (j != vbaid)
                                                SetEvent(linksync[j]);
                                    WaitForSingleObject(linksync[vbaid], 1); //linktimeout //wait until this gba allowed to move (to prevent both GBAs from using 0x25 at the same time)
                                    ResetEvent(linksync[vbaid]); //lock this gba, don't allow this gba to move (prevent sending another data too fast w/o giving the other side chances to read it)
                                    if (!rfu_ishost && linkmem->rfu_is_host[vbaid]) {
                                        linkmem->rfu_is_host[vbaid] = 0;
                                        break;
                                    } //workaround for a bug where rfu_request failed to reset when GBA act as client
                                }
                            }
                            //SetEvent(linksync[vbaid]); //set again to reduce the lag since it will be waited again during finalization cmd
                            else {
                                //2 players connected
                                if (linkmem->numgbas >= 2 && gbaid != vbaid && linkmem->rfu_q[vbaid] > 1 && linkmem->rfu_signal[vbaid] && linkmem->rfu_signal[gbaid]) {
                                    if (!rfu_ishost)
                                        SetEvent(linksync[gbaid]);
                                    else //unlock other gba, allow other gba to move (sending their data)  //is max value of vbaid=1 ?
                                        for (int j = 0; j < linkmem->numgbas; j++)
                                            if (j != vbaid)
                                                SetEvent(linksync[j]);
                                    WaitForSingleObject(linksync[vbaid], speedhack ? 1 : linktimeout); //wait until this gba allowed to move
                                    ResetEvent(linksync[vbaid]); //lock this gba, don't allow this gba to move (prevent sending another data too fast w/o giving the other side chances to read it)
                                }
                            }
                            if (linkmem->rfu_q[vbaid] < 2) {
                                rfu_cansend = true;
                                linkmem->rfu_q[vbaid] = 0; //rfu_qsend;
                                linkmem->rfu_qid[vbaid] = 0; //don't wait with speedhack
                            } else if (!speedhack)
                                rfu_waiting = true;
                        } else if (rfu_cmd == 0xa8 || rfu_cmd == 0xb6) {
                            //wait for [important] data when previously sent is important data, might only need to wait for the 1st 0x25 cmd
                            // bool ok = false;
                        } else if (rfu_cmd == 0x11 || rfu_cmd == 0x1a || rfu_cmd == 0x26) {
                            if (rfu_lastcmd2 == 0x24)
                                rfu_waiting = true;
                        }
                    }
                    if (rfu_waiting)
                        rfu_buf = READ32LE(&LinkIoMem()[COMM_SIODATA32_L]);
                    else
                        rfu_buf = 0x80000000;
                } else if (siodata_h == 0x8000) //finalize cmd, the game will send this when polarity reversed (expecting something)
                {
                    rfu_qrecv_broadcast_data_len = 0;
                    if (rfu_cmd2 == 0xee) {
                        if (rfu_masterdata[0] == 2) //is this value of 2 related to polarity?
                            rfu_polarity = 0; //to normalize polarity after finalize looks more proper
                        rfu_buf = 0x99660000 | (rfu_qrecv_broadcast_data_len << 8) | (rfu_cmd2 ^ 0x80);
                    } else {
                        switch (rfu_cmd) {
                        case 0x1a: // check if someone joined
                            if (linkmem->rfu_is_host[vbaid]) {
                                gbaidx = gbaid;
                                do {
                                    gbaidx = (gbaidx + 1) % linkmem->numgbas;
                                    if (gbaidx != vbaid && linkmem->rfu_reqid[gbaidx] == (vbaid << 3) + 0x61f1)
                                        rfu_masterdata[rfu_qrecv_broadcast_data_len++] = (gbaidx << 3) + 0x61f1;
                                    log("qrecv++ %d\n", rfu_qrecv_broadcast_data_len);
                                } while (gbaidx != gbaid && linkmem->numgbas >= 2);
                                if (rfu_qrecv_broadcast_data_len > 0) {
                                    bool ok = false;
                                    for (int i = 0; i < rfu_numclients; i++)
                                        if ((rfu_clientlist[i] & 0xffff) == rfu_masterdata[0]) {
                                            ok = true;
                                            break;
                                        }
                                    if (!ok) {
                                        rfu_curclient = rfu_numclients;
                                        linkmem->rfu_clientidx[(rfu_masterdata[0] - 0x61f1) >> 3] = rfu_numclients;
                                        rfu_clientlist[rfu_numclients] = rfu_masterdata[0] | (rfu_numclients << 16);
                                        rfu_numclients++;
                                        gbaid = (rfu_masterdata[0] - 0x61f1) >> 3;
                                        linkmem->rfu_signal[gbaid] = 0xffffffff >> ((3 - (rfu_numclients - 1)) << 3);
                                    }
                                    if (gbaid == vbaid) {
                                        gbaid = (rfu_masterdata[0] - 0x61f1) >> 3;
                                    }
                                    rfu_state = RFU_RECV;
                                }
                            }
                            if (rfu_numclients > 0) {
                                for (int i = 0; i < rfu_numclients; i++)
                                    rfu_masterdata[i] = rfu_clientlist[i];
                            }
                            rfu_id = (uint16_t)((gbaid << 3) + 0x61f1);
                            rfu_cmd ^= 0x80;
                            break;
                        case 0x1f: // join a room as client
                            // TODO: to fix infinte send&recv w/o giving much cance to update the screen when both side acting as client
                            // on MarioGolfAdv lobby(might be due to leftover data when switching from host to join mode at the same time?)
                            rfu_id = (uint16_t)rfu_masterdata[0];
                            gbaid = (rfu_id - 0x61f1) >> 3;
                            rfu_idx = rfu_id;
                            gbaidx = gbaid;
                            rfu_lastcmd2 = 0;
                            numtransfers = 0;
                            linkmem->rfu_q[vbaid] = 0; //to prevent leftover data from previous session received immediately in the new session
                            linkmem->rfu_reqid[vbaid] = rfu_id;
                            // TODO:might failed to reset rfu_request when being accessed by otherside at the same time, sometimes both acting
                            // as client but one of them still have request[vbaid]!=0 //to prevent both GBAs from acting as Host, client can't
                            // be a host at the same time
                            linkmem->rfu_is_host[vbaid] = 0;
                            if (vbaid != gbaid) {
                                linkmem->rfu_signal[vbaid] = 0x00ff;
                                linkmem->rfu_is_host[gbaid] |= 1 << vbaid; // tells the other GBA(a host) that someone(a client) is joining
                            }
                            rfu_cmd ^= 0x80;
                            break;
                        case 0x1e: // receive broadcast data
                            numtransfers = 0;
                            rfu_numclients = 0;
                            linkmem->rfu_is_host[vbaid] = 0; //to prevent both GBAs from acting as Host and thinking both of them have Client?
                            linkmem->rfu_q[vbaid] = 0; //to prevent leftover data from previous session received immediately in the new session
                            // fallthrough
                        case 0x1d: // no visible difference
                            linkmem->rfu_is_host[vbaid] = 0;
                            memset(rfu_masterdata, 0, sizeof(linkmem->rfu_broadcastdata[vbaid]));
                            rfu_qrecv_broadcast_data_len = 0;
                            for (int i = 0; i < linkmem->numgbas; i++) {
                                if (i != vbaid && linkmem->rfu_broadcastdata[i][0]) {
                                    memcpy(&rfu_masterdata[rfu_qrecv_broadcast_data_len], linkmem->rfu_broadcastdata[i], sizeof(linkmem->rfu_broadcastdata[i]));
                                    rfu_qrecv_broadcast_data_len += 7;
                                }
                            }
                            // is this needed? to prevent MarioGolfAdv from joining it's own room when switching
                            // from host to client mode due to left over room data in the game buffer?
                            // if(rfu_qrecv==0) rfu_qrecv = 7;
                            if (rfu_qrecv_broadcast_data_len > 0)
                                rfu_state = RFU_RECV;
                            rfu_polarity = 0;
                            rfu_counter = 0;
                            rfu_cmd ^= 0x80;
                            break;
                        case 0x16: // send broadcast data (ie. room name)
                            //start broadcasting here may cause client to join other client in pokemon coloseum
                            //linkmem->rfu_bdata[vbaid][0] = (vbaid<<3)+0x61f1;
                            //linkmem->rfu_q[vbaid] = 0;
                            rfu_cmd ^= 0x80;
                            break;
                        case 0x11: // get signal strength
                            //Switch remote id
                            if (linkmem->rfu_is_host[vbaid]) { //is a host
                                /*//gbaid = 1-vbaid; //linkmem->rfu_request[vbaid] & 1;
								gbaidx = gbaid;
								do {
								gbaidx = (gbaidx+1) % linkmem->numgbas;
								} while (gbaidx!=gbaid && linkmem->numgbas>=2 && (linkmem->rfu_reqid[gbaidx]!=(vbaid<<3)+0x61f1 || linkmem->rfu_q[gbaidx]<=0));
								if (gbaidx!=vbaid) {
								gbaid = gbaidx;
								rfu_id = (gbaid<<3)+0x61f1;
								}*/
                                /*if(rfu_numclients>0) {
								rfu_curclient = (rfu_curclient+1) % rfu_numclients;
								rfu_id = rfu_clientlist[rfu_curclient];
								gbaid = (rfu_id-0x61f1)>>3;
								}*/
                            }
                            //check signal
                            if (linkmem->numgbas >= 2 && (linkmem->rfu_is_host[vbaid] | linkmem->rfu_is_host[gbaid])) //signal only good when connected
                                if (rfu_ishost) { //update, just incase there are leaving clients
                                    uint8_t rfureq = linkmem->rfu_is_host[vbaid];
                                    uint8_t oldnum = rfu_numclients;
                                    rfu_numclients = 0;
                                    for (int i = 0; i < 8; i++) {
                                        if (rfureq & 1)
                                            rfu_numclients++;
                                        rfureq >>= 1;
                                    }
                                    if (rfu_numclients > oldnum)
                                        rfu_numclients = oldnum; //must not be higher than old value, which means the new client haven't been processed by 0x1a cmd yet
                                    linkmem->rfu_signal[vbaid] = 0xffffffff >> ((4 - rfu_numclients) << 3);
                                } else
                                    linkmem->rfu_signal[vbaid] = linkmem->rfu_signal[gbaid];
                            else
                                linkmem->rfu_signal[vbaid] = 0;
                            if (rfu_ishost) {
                                //linkmem->rfu_signal[vbaid] = 0x00ff; //host should have signal to prevent it from canceling the room? (may cause Digimon Racing host not knowing when a client leaving the room)
                                /*for (int i=0;i<linkmem->numgbas;i++)
								if (i!=vbaid && linkmem->rfu_reqid[i]==(vbaid<<3)+0x61f1) {
								rfu_masterdata[rfu_qrecv++] = linkmem->rfu_signal[i];
								}*/
                                //int j = 0;
                                /*int i = gbaid;
								if (linkmem->numgbas>=2)
								do {
								if (i!=vbaid && linkmem->rfu_reqid[i]==(vbaid<<3)+0x61f1) rfu_masterdata[rfu_qrecv++] = linkmem->rfu_signal[i];
								i = (i+1) % linkmem->numgbas;
								} while (i!=gbaid);*/
                                /*if(rfu_numclients>0)
								for(int i=0; i<rfu_numclients; i++) {
								uint32_t cid = (rfu_clientlist[i] & 0x0ffff);
								if(cid>=0x61f1) {
								cid = (cid-0x61f1)>>3;
								rfu_masterdata[rfu_qrecv++] = linkmem->rfu_signal[cid] = 0xffffffff>>((3-linkmem->rfu_clientidx[cid])<<3); //0x0ff << (linkmem->rfu_clientidx[cid]<<3);
								}
								}*/
                                //rfu_masterdata[0] = (uint32_t)linkmem->rfu_signal[vbaid];
                            }
                            if (rfu_qrecv_broadcast_data_len == 0) {
                                rfu_qrecv_broadcast_data_len = 1;
                                rfu_masterdata[0] = (uint32_t)linkmem->rfu_signal[vbaid];
                            }
                            if (rfu_qrecv_broadcast_data_len > 0) {
                                rfu_state = RFU_RECV;
                                int hid = vbaid;
                                if (!rfu_ishost)
                                    hid = gbaid;
                                rfu_masterdata[rfu_qrecv_broadcast_data_len - 1] = (uint32_t)linkmem->rfu_signal[hid];
                            }
                            rfu_cmd ^= 0x80;
                            //rfu_polarity = 0;
                            //rfu_transfer_end = 2048; //make it longer, giving time for data to come (since 0x26 usually used after 0x11)
                            /*//linktime = -2048; //1; //0;
							//numtransfers++; //not needed, just to keep track
							if ((numtransfers++) == 0) linktime = 1; //0; //might be needed to synchronize both performance? //numtransfers used to reset linktime to prevent it from reaching beyond max value of integer? //seems to be needed? otherwise data can't be received properly? //related to 0x24?
							linkmem->rfu_linktime[vbaid] = linktime; //save the ticks before changed to synchronize performance
							rfu_transfer_end = linkmem->rfu_linktime[gbaid] - linktime + 256; //waiting ticks = ticks difference between GBAs send/recv? //is max value of vbaid=1 ?
							if (rfu_transfer_end < 256) //lower/unlimited = faster client but slower host
							rfu_transfer_end = 256; //need to be positive for balanced performance in both GBAs?
							linktime = -rfu_transfer_end; //needed to synchronize performance on both side*/
                            break;
                        case 0x33: // rejoin status check?
                            if (linkmem->rfu_signal[vbaid] || numtransfers == 0)
                                rfu_masterdata[0] = 0;
                            else //0=success
                                rfu_masterdata[0] = (uint32_t)-1; //0xffffffff; //1=failed, 2++ = reserved/invalid, we use invalid value to let the game retries 0x33 until signal restored
                            rfu_cmd ^= 0x80;
                            rfu_state = RFU_RECV;
                            rfu_qrecv_broadcast_data_len = 1;
                            break;
                        case 0x14: // reset current client index and error check?
                            if ((linkmem->rfu_signal[vbaid] || numtransfers == 0) && gbaid != vbaid)
                                rfu_masterdata[0] = ((!rfu_ishost ? 0x100 : 0 + linkmem->rfu_clientidx[gbaid]) << 16) | ((gbaid << 3) + 0x61f1);
                            rfu_masterdata[0] = 0; //0=error, non-zero=good?
                            rfu_cmd ^= 0x80;
                            rfu_state = RFU_RECV;
                            rfu_qrecv_broadcast_data_len = 1;
                            break;
                        case 0x13: // error check?
                            if (linkmem->rfu_signal[vbaid] || numtransfers == 0 || rfu_initialized)
                                rfu_masterdata[0] = ((rfu_ishost ? 0x100 : 0 + linkmem->rfu_clientidx[vbaid]) << 16) | ((vbaid << 3) + 0x61f1);
                            else //high word should be 0x0200 ? is 0x0200 means 1st client and 0x4000 means 2nd client?
                                rfu_masterdata[0] = 0; //0=error, non-zero=good?
                            rfu_cmd ^= 0x80;
                            rfu_state = RFU_RECV;
                            rfu_qrecv_broadcast_data_len = 1;
                            break;
                        case 0x20: // client, this has something to do with 0x1f
                            rfu_masterdata[0] = (linkmem->rfu_clientidx[vbaid]) << 16; //needed for client
                            rfu_masterdata[0] |= (vbaid << 3) + 0x61f1; //0x1234; //0x641b; //max id value? Encryption key or Station Mode? (0xFBD9/0xDEAD=Access Point mode?)
                            linkmem->rfu_q[vbaid] = 0; //to prevent leftover data from previous session received immediately in the new session
                            linkmem->rfu_is_host[vbaid] = 0; //TODO:may not works properly, sometimes both acting as client but one of them still have request[vbaid]!=0 //to prevent both GBAs from acting as Host, client can't be a host at the same time
                            if (linkmem->rfu_signal[gbaid] < linkmem->rfu_signal[vbaid])
                                linkmem->rfu_signal[gbaid] = linkmem->rfu_signal[vbaid];
                            rfu_polarity = 0;
                            rfu_state = RFU_RECV;
                            rfu_qrecv_broadcast_data_len = 1;
                            rfu_cmd ^= 0x80;
                            break;
                        case 0x21: // client, this too
                            rfu_masterdata[0] = (linkmem->rfu_clientidx[vbaid]) << 16; //not needed?
                            rfu_masterdata[0] |= (vbaid << 3) + 0x61f1; //0x641b; //max id value? Encryption key or Station Mode? (0xFBD9/0xDEAD=Access Point mode?)
                            linkmem->rfu_q[vbaid] = 0; //to prevent leftover data from previous session received immediately in the new session
                            linkmem->rfu_is_host[vbaid] = 0; //TODO:may not works properly, sometimes both acting as client but one of them still have request[vbaid]!=0 //to prevent both GBAs from acting as Host, client can't be a host at the same time
                            rfu_polarity = 0;
                            rfu_state = RFU_RECV; //3;
                            rfu_qrecv_broadcast_data_len = 1;
                            rfu_cmd ^= 0x80;
                            break;

                        case 0x19: // server bind/start listening for client to join, may be used in the middle of host<->client communication w/o causing clients to dc?
                            //linkmem->rfu_request[vbaid] = 0; //to prevent both GBAs from acting as Host and thinking both of them have Client?
                            linkmem->rfu_q[vbaid] = 0; //to prevent leftover data from previous session received immediately in the new session
                            linkmem->rfu_broadcastdata[vbaid][0] = (vbaid << 3) + 0x61f1; //start broadcasting room name
                            linkmem->rfu_clientidx[vbaid] = 0;
                            //numtransfers = 0;
                            //rfu_numclients = 0;
                            //rfu_curclient = 0;
                            //rfu_lastcmd2 = 0;
                            //rfu_polarity = 0;
                            rfu_ishost = true;
                            rfu_cmd ^= 0x80;
                            break;

                        case 0x1c: //client, might reset some data?
                            //linkmem->rfu_request[vbaid] = 0; //to prevent both GBAs from acting as Host and thinking both of them have Client
                            //linkmem->rfu_bdata[vbaid][0] = 0; //stop broadcasting room name
                            rfu_ishost = false; //TODO: prevent both GBAs act as client but one of them have rfu_request[vbaid]!=0 on MarioGolfAdv lobby
                            //rfu_polarity = 0;
                            rfu_numclients = 0;
                            rfu_curclient = 0;
                            //c_s.Lock();
                            linkmem->rfu_listfront[vbaid] = 0;
                            linkmem->rfu_listback[vbaid] = 0;
                            linkmem->rfu_q[vbaid] = 0; //to prevent leftover data from previous session received immediately in the new session
                            //DATALIST.clear();
                            //c_s.Unlock();
                            // fallthrough
                        case 0x1b: //host, might reset some data? may be used in the middle of host<->client communication w/o causing clients to dc?
                            //linkmem->rfu_request[vbaid] = 0; //to prevent both GBAs from acting as Client and thinking one of them is a Host?
                            linkmem->rfu_broadcastdata[vbaid][0] = 0; //0 may cause player unable to join in pokemon union room?
                            //numtransfers = 0;
                            //linktime = 1;
                            rfu_cmd ^= 0x80;
                            break;

                        case 0x30: //reset some data
                            if (vbaid != gbaid) { //(linkmem->numgbas >= 2)
                                //linkmem->rfu_signal[gbaid] = 0;
                                linkmem->rfu_is_host[gbaid] &= ~(1 << vbaid); //linkmem->rfu_request[gbaid] = 0;
                                SetEvent(linksync[gbaid]); //allow other gba to move
                            }
                            //WaitForSingleObject(linksync[vbaid], 40/*linktimeout*/);
                            while (linkmem->rfu_signal[vbaid]) {
                                WaitForSingleObject(linksync[vbaid], 1 /*linktimeout*/);
                                linkmem->rfu_signal[vbaid] = 0;
                                linkmem->rfu_is_host[vbaid] = 0; //There is a possibility where rfu_request/signal didn't get zeroed here when it's being read by the other GBA at the same time
                                //SleepEx(1,true);
                            }
                            //c_s.Lock();
                            linkmem->rfu_listfront[vbaid] = 0;
                            linkmem->rfu_listback[vbaid] = 0;
                            linkmem->rfu_q[vbaid] = 0; //to prevent leftover data from previous session received immediately in the new session
                            //DATALIST.clear();
                            linkmem->rfu_proto[vbaid] = 0;
                            linkmem->rfu_reqid[vbaid] = 0;
                            linkmem->rfu_linktime[vbaid] = 0;
                            linkmem->rfu_gdata[vbaid] = 0;
                            linkmem->rfu_broadcastdata[vbaid][0] = 0;
                            //c_s.Unlock();
                            rfu_polarity = 0; //is this included?
                            //linkid = -1; //0;
                            numtransfers = 0;
                            rfu_numclients = 0;
                            rfu_curclient = 0;
                            linktime = 1; //0; //reset here instead of at 0x24/0xa5/0xa7
                            /*rfu_id = 0;
							rfu_idx = 0;
							gbaid = vbaid;
							gbaidx = gbaid;
							rfu_ishost = false;
							rfu_isfirst = false;*/
                            rfu_cmd ^= 0x80;
                            SetEvent(linksync[vbaid]); //may not be needed
                            break;

                        case 0x3d: // init/reset rfu data
                            rfu_initialized = false;
                            // fallthrough
                        case 0x10: // init/reset rfu data
                            if (vbaid != gbaid) { //(linkmem->numgbas >= 2)
                                //linkmem->rfu_signal[gbaid] = 0;
                                linkmem->rfu_is_host[gbaid] &= ~(1 << vbaid); //linkmem->rfu_request[gbaid] = 0;
                                SetEvent(linksync[gbaid]); //allow other gba to move
                            }
                            //WaitForSingleObject(linksync[vbaid], 40/*linktimeout*/);
                            while (linkmem->rfu_signal[vbaid]) {
                                WaitForSingleObject(linksync[vbaid], 1 /*linktimeout*/);
                                linkmem->rfu_signal[vbaid] = 0;
                                linkmem->rfu_is_host[vbaid] = 0; //There is a possibility where rfu_request/signal didn't get zeroed here when it's being read by the other GBA at the same time
                                //SleepEx(1,true);
                            }
                            //c_s.Lock();
                            linkmem->rfu_listfront[vbaid] = 0;
                            linkmem->rfu_listback[vbaid] = 0;
                            linkmem->rfu_q[vbaid] = 0; //to prevent leftover data from previous session received immediately in the new session
                            //DATALIST.clear();
                            linkmem->rfu_proto[vbaid] = 0;
                            linkmem->rfu_reqid[vbaid] = 0;
                            linkmem->rfu_linktime[vbaid] = 0;
                            linkmem->rfu_gdata[vbaid] = 0;
                            linkmem->rfu_broadcastdata[vbaid][0] = 0;
                            //c_s.Unlock();
                            rfu_polarity = 0; //is this included?
                            //linkid = -1; //0;
                            numtransfers = 0;
                            rfu_numclients = 0;
                            rfu_curclient = 0;
                            linktime = 1; //0; //reset here instead of at 0x24/0xa5/0xa7
                            rfu_id = 0;
                            rfu_idx = 0;
                            gbaid = vbaid;
                            gbaidx = gbaid;
                            rfu_ishost = false;
                            rfu_qrecv_broadcast_data_len = 0;
                            SetEvent(linksync[vbaid]); //may not be needed
                            rfu_cmd ^= 0x80;
                            break;

                        case 0x36: //does it expect data returned?
                        case 0x26:
                            //Switch remote id to available data
                            /*//if(vbaid==gbaid) {
							if(linkmem->numgbas>=2)
							if((linkmem->rfu_q[gbaid]<=0) || !(linkmem->rfu_qid[gbaid] & (1<<vbaid))) //current remote id doesn't have data
							//do
							{
							if(rfu_numclients>0) { //is a host
							uint8_t cc = rfu_curclient;
							do {
							rfu_curclient = (rfu_curclient+1) % rfu_numclients;
							rfu_idx = rfu_clientlist[rfu_curclient];
							gbaidx = (rfu_idx-0x61f1)>>3;
							} while (!AppTerminated && cc!=rfu_curclient && rfu_numclients>=1 && (!(linkmem->rfu_qid[gbaidx] & (1<<vbaid)) || linkmem->rfu_q[gbaidx]<=0));
							if (cc!=rfu_curclient) { //gbaidx!=vbaid && gbaidx!=gbaid
							gbaid = gbaidx;
							rfu_id = rfu_idx;
							//log("%d  Switch%02X:%d\n",GetTickCount(),rfu_cmd,gbaid);
							//if(linkmem->rfu_q[gbaid]>0 || rfu_lastcmd2==0)
							//break;
							}
							}
							//SleepEx(1,true);
							} //while (!AppTerminated && gbaid!=vbaid && linkmem->numgbas>=2 && linkmem->rfu_signal[gbaid] && linkmem->rfu_q[gbaid]<=0 && linkmem->rfu_q[vbaid]>0 && (GetTickCount()-rfu_lasttime)<1); //(DWORD)linktimeout
							}*/

                            //Wait for data

                            //Read data when available
                            /*if((linkmem->rfu_qid[gbaid] & (1<<vbaid))) //data is for this GBA
							if((rfu_qrecv=rfu_masterq=linkmem->rfu_q[gbaid])!=0) { //data size > 0
							memcpy(rfu_masterdata, linkmem->linkdata[gbaid], min(rfu_masterq<<2,sizeof(rfu_masterdata))); //128 //read data from other GBA
							linkmem->rfu_qid[gbaid] &= ~(1<<vbaid); //mark as received by this GBA
							if(linkmem->rfu_request[gbaid]) linkmem->rfu_qid[gbaid] &= linkmem->rfu_request[gbaid]; //remask if it's host, just incase there are client leaving multiplayer
							if(!linkmem->rfu_qid[gbaid]) linkmem->rfu_q[gbaid] = 0; //mark that it has been fully received
							if(!linkmem->rfu_q[gbaid]) SetEvent(linksync[gbaid]); // || (rfu_ishost && linkmem->rfu_qid[gbaid]!=linkmem->rfu_request[gbaid])
							//ResetEvent(linksync[vbaid]); //linksync[vbaid] //lock this gba, don't allow this gba to move (prevent both GBA using 0x25 at the same time) //slower but improve stability by preventing both GBAs from using 0x25 at the same time
							//SetEvent(linksync[1-vbaid]); //unlock other gba, allow other gba to move (sending their data) //faster but may affect stability and cause both GBAs using 0x25 at the same time, too fast communication could also cause the game from updating the screen
							}*/
                            bool ok;
                            int ctr;
                            ctr = 0;
                            //WaitForSingleObject(linksync[vbaid], linktimeout); //wait until unlocked
                            //ResetEvent(linksync[vbaid]); //lock it so noone can access it
                            if (linkmem->rfu_listfront[vbaid] != linkmem->rfu_listback[vbaid]) //data existed
                                do {
                                    uint8_t tmpq = linkmem->rfu_datalist[vbaid][linkmem->rfu_listfront[vbaid]].len; //(uint8_t)linkmem->rfu_qlist[vbaid][linkmem->rfu_listfront[vbaid]];
                                    ok = false;
                                    if (tmpq != rfu_qrecv_broadcast_data_len)
                                        ok = true;
                                    else
                                        for (int i = 0; i < tmpq; i++)
                                            if (linkmem->rfu_datalist[vbaid][linkmem->rfu_listfront[vbaid]].data[i] != rfu_masterdata[i]) {
                                                ok = true;
                                                break;
                                            }

                                    if (tmpq == 0 && ctr == 0)
                                        ok = true; //0-size data

                                    if (ok) //next data is not a duplicate of currently unprocessed data
                                        if (rfu_qrecv_broadcast_data_len < 2 || tmpq > 1) {
                                            if (rfu_qrecv_broadcast_data_len > 1) { //stop here if next data is different than currently unprocessed non-ping data
                                                linkmem->rfu_linktime[gbaid] = linkmem->rfu_datalist[vbaid][linkmem->rfu_listfront[vbaid]].time;
                                                break;
                                            }

                                            if (tmpq >= rfu_qrecv_broadcast_data_len) {
                                                rfu_masterq = rfu_qrecv_broadcast_data_len = tmpq;
                                                gbaid = linkmem->rfu_datalist[vbaid][linkmem->rfu_listfront[vbaid]].gbaid;
                                                rfu_id = (uint16_t)((gbaid << 3) + 0x61f1);
                                                if (rfu_ishost)
                                                    rfu_curclient = (uint8_t)linkmem->rfu_clientidx[gbaid];
                                                if (rfu_qrecv_broadcast_data_len != 0) { //data size > 0
                                                    memcpy(rfu_masterdata, linkmem->rfu_datalist[vbaid][linkmem->rfu_listfront[vbaid]].data, std::min(rfu_masterq << 2, (int)sizeof(rfu_masterdata)));
                                                }
                                            }
                                        } //else log("%08X  CMD26 Skip: %d %d %d\n",GetTickCount(),rfu_qrecv,linkmem->rfu_q[gbaid],tmpq);

                                    linkmem->rfu_listfront[vbaid]++;
                                    ctr++;

                                    ok = (linkmem->rfu_listfront[vbaid] != linkmem->rfu_listback[vbaid] && linkmem->rfu_datalist[vbaid][linkmem->rfu_listfront[vbaid]].gbaid == gbaid);
                                } while (ok);
                            //SetEvent(linksync[vbaid]); //unlock it so anyone can access it

                            if (rfu_qrecv_broadcast_data_len > 0) { //data was available
                                rfu_state = RFU_RECV;
                                rfu_counter = 0;
                                rfu_lastcmd2 = 0;

                                //Switch remote id to next remote id
                                /*if (linkmem->rfu_request[vbaid]) { //is a host
									if(rfu_numclients>0) {
									rfu_curclient = (rfu_curclient+1) % rfu_numclients;
									rfu_id = rfu_clientlist[rfu_curclient];
									gbaid = (rfu_id-0x61f1)>>3;
									//log("%d  SwitchNext%02X:%d\n",GetTickCount(),rfu_cmd,gbaid);
									}
									}*/
                            }
                            /*if(vbaid!=gbaid && linkmem->rfu_request[vbaid] && linkmem->rfu_request[gbaid])
								MessageBox(0,_T("Both GBAs are Host!"),_T("Warning"),0);*/
                            rfu_cmd ^= 0x80;
                            break;

                        case 0x24: // send [non-important] data (used by server often)
                            //numtransfers++; //not needed, just to keep track
                            if ((numtransfers++) == 0)
                                linktime = 1; //needed to synchronize both performance and for Digimon Racing's client to join successfully //numtransfers used to reset linktime to prevent it from reaching beyond max value of integer? //numtransfers doesn't seems to be used?
                            //linkmem->rfu_linktime[vbaid] = linktime; //save the ticks before reseted to zero

                            if (rfu_cansend) {
                                /*memcpy(linkmem->rfu_data[vbaid],rfu_masterdata,4*rfu_qsend2);
								linkmem->rfu_proto[vbaid] = 0; //UDP-like
								if(rfu_ishost)
								linkmem->rfu_qid[vbaid] = linkmem->rfu_request[vbaid]; else
								linkmem->rfu_qid[vbaid] |= 1<<gbaid;
								linkmem->rfu_q[vbaid] = rfu_qsend2;*/
                                if (rfu_ishost) {
                                    for (int j = 0; j < linkmem->numgbas; j++)
                                        if (j != vbaid) {
                                            WaitForSingleObject(linksync[j], linktimeout); //wait until unlocked
                                            ResetEvent(linksync[j]); //lock it so noone can access it
                                            memcpy(linkmem->rfu_datalist[j][linkmem->rfu_listback[j]].data, rfu_masterdata, 4 * rfu_qsend2);
                                            linkmem->rfu_datalist[j][linkmem->rfu_listback[j]].gbaid = (uint8_t)vbaid;
                                            linkmem->rfu_datalist[j][linkmem->rfu_listback[j]].len = rfu_qsend2;
                                            linkmem->rfu_datalist[j][linkmem->rfu_listback[j]].time = linktime;
                                            linkmem->rfu_listback[j]++;
                                            SetEvent(linksync[j]); //unlock it so anyone can access it
                                        }
                                } else if (vbaid != gbaid) {
                                    WaitForSingleObject(linksync[gbaid], linktimeout); //wait until unlocked
                                    ResetEvent(linksync[gbaid]); //lock it so noone can access it
                                    memcpy(linkmem->rfu_datalist[gbaid][linkmem->rfu_listback[gbaid]].data, rfu_masterdata, 4 * rfu_qsend2);
                                    linkmem->rfu_datalist[gbaid][linkmem->rfu_listback[gbaid]].gbaid = (uint8_t)vbaid;
                                    linkmem->rfu_datalist[gbaid][linkmem->rfu_listback[gbaid]].len = rfu_qsend2;
                                    linkmem->rfu_datalist[gbaid][linkmem->rfu_listback[gbaid]].time = linktime;
                                    linkmem->rfu_listback[gbaid]++;
                                    SetEvent(linksync[gbaid]); //unlock it so anyone can access it
                                }
                            } else {
                                //log("%08X : IgnoredSend[%02X] %d\n", GetTickCount(), rfu_cmd, rfu_qsend2);
                            }

                            linktime = 0; //need to zeroed when sending? //0 might cause slowdown in performance
                            rfu_cmd ^= 0x80;
                            //linkid = -1; //not needed?
                            break;

                        case 0x25: // send [important] data & wait for [important?] reply data
                        case 0x35: // send [important] data & wait for [important?] reply data
                            //numtransfers++; //not needed, just to keep track
                            if ((numtransfers++) == 0)
                                linktime = 1; //0; //might be needed to synchronize both performance? //numtransfers used to reset linktime to prevent it from reaching beyond max value of integer? //seems to be needed? otherwise data can't be received properly? //related to 0x24?
                            //linktime = 0;
                            //linkmem->rfu_linktime[vbaid] = linktime; //save the ticks before changed to synchronize performance

                            if (rfu_cansend && rfu_qsend2 > 0) {
                                /*memcpy(linkmem->rfu_data[vbaid],rfu_masterdata,4*rfu_qsend2);
								linkmem->rfu_proto[vbaid] = 1; //TCP-like
								if(rfu_ishost)
								linkmem->rfu_qid[vbaid] = linkmem->rfu_request[vbaid]; else
								linkmem->rfu_qid[vbaid] |= 1<<gbaid;
								linkmem->rfu_q[vbaid] = rfu_qsend2;*/
                                if (rfu_ishost) {
                                    for (int j = 0; j < linkmem->numgbas; j++)
                                        if (j != vbaid) {
                                            WaitForSingleObject(linksync[j], linktimeout); //wait until unlocked
                                            ResetEvent(linksync[j]); //lock it so noone can access it
                                            memcpy(linkmem->rfu_datalist[j][linkmem->rfu_listback[j]].data, rfu_masterdata, 4 * rfu_qsend2);
                                            linkmem->rfu_datalist[j][linkmem->rfu_listback[j]].gbaid = (uint8_t)vbaid;
                                            linkmem->rfu_datalist[j][linkmem->rfu_listback[j]].len = rfu_qsend2;
                                            linkmem->rfu_datalist[j][linkmem->rfu_listback[j]].time = linktime;
                                            linkmem->rfu_listback[j]++;
                                            SetEvent(linksync[j]); //unlock it so anyone can access it
                                        }
                                } else if (vbaid != gbaid) {
                                    WaitForSingleObject(linksync[gbaid], linktimeout); //wait until unlocked
                                    ResetEvent(linksync[gbaid]); //lock it so noone can access it
                                    memcpy(linkmem->rfu_datalist[gbaid][linkmem->rfu_listback[gbaid]].data, rfu_masterdata, 4 * rfu_qsend2);
                                    linkmem->rfu_datalist[gbaid][linkmem->rfu_listback[gbaid]].gbaid = (uint8_t)vbaid;
                                    linkmem->rfu_datalist[gbaid][linkmem->rfu_listback[gbaid]].len = rfu_qsend2;
                                    linkmem->rfu_datalist[gbaid][linkmem->rfu_listback[gbaid]].time = linktime;
                                    linkmem->rfu_listback[gbaid]++;
                                    SetEvent(linksync[gbaid]); //unlock it so anyone can access it
                                }
                            } else {
                                //log("%08X : IgnoredSend[%02X] %d\n", GetTickCount(), rfu_cmd, rfu_qsend2);
                            }
                            //numtransfers++; //not needed, just to keep track
                            //if((numtransfers++)==0) linktime = 1; //may not be needed here?
                            //linkmem->rfu_linktime[vbaid] = linktime; //may not be needed here? save the ticks before reseted to zero
                            //linktime = 0; //may not be needed here? //need to zeroed when sending? //0 might cause slowdown in performance
                            //TODO: there is still a chance for 0x25 to be used at the same time on both GBA (both GBAs acting as client but keep sending & receiving using 0x25 & 0x26 for infinity w/o updating the screen much)
                            //Waiting here for previous data to be received might be too late! as new data already sent before finalization cmd
                            // fallthrough
                        case 0x27: // wait for data ?
                        case 0x37: // wait for data ?
                            //numtransfers++; //not needed, just to keep track
                            if ((numtransfers++) == 0)
                                linktime = 1; //0; //might be needed to synchronize both performance? //numtransfers used to reset linktime to prevent it from reaching beyond max value of integer? //seems to be needed? otherwise data can't be received properly? //related to 0x24?
                            //linktime = 0;
                            //linkmem->rfu_linktime[vbaid] = linktime; //save the ticks before changed to synchronize performance

                            if (rfu_ishost) {
                                for (int j = 0; j < linkmem->numgbas; j++)
                                    if (j != vbaid) {
                                        WaitForSingleObject(linksync[j], linktimeout); //wait until unlocked
                                        ResetEvent(linksync[j]); //lock it so noone can access it
                                        //memcpy(linkmem->rfu_datalist[j][linkmem->rfu_listback[j]].data,rfu_masterdata,4*rfu_qsend2);
                                        linkmem->rfu_datalist[j][linkmem->rfu_listback[j]].gbaid = (uint8_t)vbaid;
                                        linkmem->rfu_datalist[j][linkmem->rfu_listback[j]].len = 0; //rfu_qsend2;
                                        linkmem->rfu_datalist[j][linkmem->rfu_listback[j]].time = linktime;
                                        linkmem->rfu_listback[j]++;
                                        SetEvent(linksync[j]); //unlock it so anyone can access it
                                    }
                            } else if (vbaid != gbaid) {
                                WaitForSingleObject(linksync[gbaid], linktimeout); //wait until unlocked
                                ResetEvent(linksync[gbaid]); //lock it so noone can access it
                                //memcpy(linkmem->rfu_datalist[gbaid][linkmem->rfu_listback[gbaid]].data,rfu_masterdata,4*rfu_qsend2);
                                linkmem->rfu_datalist[gbaid][linkmem->rfu_listback[gbaid]].gbaid = (uint8_t)vbaid;
                                linkmem->rfu_datalist[gbaid][linkmem->rfu_listback[gbaid]].len = 0; //rfu_qsend2;
                                linkmem->rfu_datalist[gbaid][linkmem->rfu_listback[gbaid]].time = linktime;
                                linkmem->rfu_listback[gbaid]++;
                                SetEvent(linksync[gbaid]); //unlock it so anyone can access it
                            }
                            //}
                            rfu_cmd ^= 0x80;
                            break;

                        case 0xee: //is this need to be processed?
                            rfu_cmd ^= 0x80;
                            rfu_polarity = 1;
                            break;

                        case 0x17: // setup or something ?
                        default:
                            rfu_cmd ^= 0x80;
                            break;

                        case 0xa5: //	2nd part of send&wait function 0x25
                        case 0xa7: //	2nd part of wait function 0x27
                        case 0xb5: //	2nd part of send&wait function 0x35?
                        case 0xb7: //	2nd part of wait function 0x37?
                            if (linkmem->rfu_listfront[vbaid] != linkmem->rfu_listback[vbaid]) {
                                rfu_polarity = 1; //reverse polarity to make the game send 0x80000000 command word (to be replied with 0x99660028 later by the adapter)
                                if (rfu_cmd == 0xa5 || rfu_cmd == 0xa7)
                                    rfu_cmd = 0x28;
                                else
                                    rfu_cmd = 0x36; //there might be 0x29 also //don't return 0x28 yet until there is incoming data (or until 500ms-6sec timeout? may reset RFU after timeout)
                            } else
                                rfu_waiting = true;

                            /*//numtransfers++; //not needed, just to keep track
							if ((numtransfers++) == 0) linktime = 1; //0; //might be needed to synchronize both performance? //numtransfers used to reset linktime to prevent it from reaching beyond max value of integer? //seems to be needed? otherwise data can't be received properly? //related to 0x24?
							//linktime = 0;
							//if (rfu_cmd==0xa5)
							linkmem->rfu_linktime[vbaid] = linktime; //save the ticks before changed to synchronize performance
							*/

                            //prevent GBAs from sending data at the same time (which may cause waiting at the same time in the case of 0x25), also gives time for the other side to read the data
                            //if (linkmem->numgbas>=2 && linkmem->rfu_signal[vbaid] && linkmem->rfu_signal[gbaid]) {
                            //	SetEvent(linksync[gbaid]); //allow other gba to move (sending their data)
                            //	WaitForSingleObject(linksync[vbaid], 1); //linktimeout //wait until this gba allowed to move
                            //	//if(rfu_cmd==0xa5)
                            //	ResetEvent(linksync[vbaid]); //don't allow this gba to move (prevent sending another data too fast w/o giving the other side chances to read it)
                            //}

                            rfu_transfer_end = linkmem->rfu_linktime[gbaid] - linktime + 1; //256; //waiting ticks = ticks difference between GBAs send/recv? //is max value of vbaid=1 ?

                            if (rfu_transfer_end > 2560) //may need to cap the max ticks to prevent some games (ie. pokemon) from getting in-game timeout due to executing too many opcodes (too fast)
                                rfu_transfer_end = 2560; //10240;

                            if (rfu_transfer_end < 256) //lower/unlimited = faster client but slower host
                                rfu_transfer_end = 256; //need to be positive for balanced performance in both GBAs?

                            linktime = -rfu_transfer_end; //needed to synchronize performance on both side
                            break;
                        }
                        if (!rfu_waiting)
                            rfu_buf = 0x99660000 | (rfu_qrecv_broadcast_data_len << 8) | rfu_cmd;
                        else
                            rfu_buf = READ32LE(&LinkIoMem()[COMM_SIODATA32_L]);
                    }
                } else { //unknown COMM word
                    // Same three-way handling as the socket path (see
                    // StartRFUSocket): a mid-session login restart (LSBs =
                    // "NI" key, e.g. 0x7FFF494E) drops to RFU_INIT with
                    // clean polarity/command state; a stray login-tail word
                    // with the 0x7FF prefix (MarioGolfAdv's 0x7FFE8001 on
                    // lobby exit) stays in RFU_COMM; anything else resyncs
                    // via a fresh login. This copy used to reset
                    // unconditionally, which broke the MarioGolfAdv case
                    // and carried stale polarity into re-logins.
                    const uint32_t com = READ32LE(&LinkIoMem()[COMM_SIODATA32_L]);
                    log("%08X : UnkCOM %08X  %04X  %08X %08X\n", GetTickCount(), com, PrevVAL, PrevCOM, PrevDAT);
                    if ((com & 0xFFFF) == 0x494E) { // login restart ("NI")
                        rfu_state = RFU_INIT;
                        rfu_polarity = 0;
                        rfu_cmd = 0;
                        rfu_cmd2 = 0;
                        rfu_lastcmd = 0;
                        rfu_lastcmd2 = 0;
                        rfu_waiting = false;
                    } else if ((com >> 20) != 0x7ff) {
                        rfu_state = RFU_INIT;
                    }
                    rfu_buf = (READ16LE(&LinkIoMem()[COMM_SIODATA32_L]) << 16) | siodata_h;
                }
                break;

            case RFU_SEND: //data following after initialize cmd
                //if(rfu_qsend==0) {rfu_state = RFU_COMM; break;}
                CurDAT = READ32LE(&LinkIoMem()[COMM_SIODATA32_L]);
                if (--rfu_qsend == 0) {
                    rfu_state = RFU_COMM;
                }

                switch (rfu_cmd) {
                case 0x16:
                    if (rfu_counter < kRfuBroadcastPayloadWords) {
                        linkmem->rfu_broadcastdata[vbaid][1 + rfu_counter] =
                            READ32LE(&LinkIoMem()[COMM_SIODATA32_L]);
                    }
                    rfu_counter++;
                    break;

                case 0x17:
                    //linkid = 1;
                    rfu_masterdata[rfu_counter++] = READ32LE(&LinkIoMem()[COMM_SIODATA32_L]);
                    break;

                case 0x1f:
                    rfu_masterdata[rfu_counter++] = READ32LE(&LinkIoMem()[COMM_SIODATA32_L]);
                    break;

                case 0x24:
                //if(linkmem->rfu_proto[vbaid]) break; //important data from 0x25 shouldn't be overwritten by 0x24
                case 0x25:
                case 0x35:
                    //if(rfu_cansend)
                    //linkmem->rfu_data[vbaid][rfu_counter++] = READ32LE(&g_ioMem[COMM_SIODATA32_L]);
                    rfu_masterdata[rfu_counter++] = READ32LE(&LinkIoMem()[COMM_SIODATA32_L]);
                    break;

                default:
                    rfu_masterdata[rfu_counter++] = READ32LE(&LinkIoMem()[COMM_SIODATA32_L]);
                    break;
                }
                rfu_buf = 0x80000000;
                break;

            case RFU_RECV: //data following after finalize cmd
                //if(rfu_qrecv==0) {rfu_state = RFU_COMM; break;}
                if (--rfu_qrecv_broadcast_data_len == 0)
                    rfu_state = RFU_COMM;

                switch (rfu_cmd) {
                case 0x9d:
                case 0x9e:
                    rfu_buf = rfu_masterdata[rfu_counter++];
                    break;

                case 0xb6:
                case 0xa6:
                    rfu_buf = rfu_masterdata[rfu_counter++];
                    break;

                case 0x91: //signal strength
                    rfu_buf = rfu_masterdata[rfu_counter++];
                    break;

                case 0xb3: //rejoin error code?
                /*UPDATE_REG(COMM_SIODATA32_L, 2); //0 = success, 1 = failed, 0x2++ = invalid
					UPDATE_REG(COMM_SIODATA32_H, 0x0000); //high word 0 = a success indication?
					break;*/
                case 0x94: //last error code? //it seems like the game doesn't care about this value
                case 0x93: //last error code? //it seems like the game doesn't care about this value
                    /*if(linkmem->rfu_signal[vbaid] || linkmem->numgbas>=2) {
					UPDATE_REG(COMM_SIODATA32_L, 0x1234);	// put anything in here
					UPDATE_REG(COMM_SIODATA32_H, 0x0200);	// also here, but it should be 0200
					} else {
					UPDATE_REG(COMM_SIODATA32_L, 0);	// put anything in here
					UPDATE_REG(COMM_SIODATA32_H, 0x0000);
					}*/
                    rfu_buf = rfu_masterdata[rfu_counter++];
                    break;

                case 0xa0:
                    //max id value? Encryption key or Station Mode? (0xFBD9/0xDEAD=Access Point mode?)
                    //high word 0 = a success indication?
                    rfu_buf = rfu_masterdata[rfu_counter++];
                    break;
                case 0xa1:
                    //max id value? the same with 0xa0 cmd?
                    //high word 0 = a success indication?
                    rfu_buf = rfu_masterdata[rfu_counter++];
                    break;

                case 0x9a:
                    rfu_buf = rfu_masterdata[rfu_counter++];
                    break;

                default: //unknown data (should use 0 or -1 as default), usually returning 0 might cause the game to think there is something wrong with the connection (ie. 0x11/0x13 cmd)
                    //0x0173 //not 0x0000 as default?
                    //0x0000
                    rfu_buf = 0xffffffff; //rfu_masterdata[rfu_counter++];
                    break;
                }
                break;
            }
            transfer_direction = 1;

            PrevVAL = value;
            PrevDAT = CurDAT;
            PrevCOM = CurCOM;
        }

        //Moved from the top to fix Mario Golf Adv from Occasionally Not Detecting wireless adapter
        /*if (value & 8) //Transfer Enable Flag Send (bit.3, 1=Disable Transfer/Not Ready)
		value &= 0xfffb; //Transfer enable flag receive (0=Enable Transfer/Ready, bit.2=bit.3 of otherside)	// A kind of acknowledge procedure
		else //(Bit.3, 0=Enable Transfer/Ready)
		value |= 4; //bit.2=1 (otherside is Not Ready)*/

        /*if (value & 1)
		value |= 0x02; //wireless always use 2Mhz speed right? this will fix MarioGolfAdv Not Detecting wireless*/

        if (rfu_polarity)
            value ^= 4; // sometimes it's the other way around
        /*value &= 0xfffb;
		value |= (value & 1)<<2;*/
        // fallthrough
    default:
        UPDATE_REG(COMM_SIOCNT, value);
        return;
    }
}

bool LinkRFUUpdate()
{
    //if (IsLinkConnected()) {
    //}
    if (rfu_enabled) {
        if (transfer_direction && rfu_transfer_end <= 0) {
            if (rfu_waiting) {
                bool ok = false;
                // uint32_t tmout = linktimeout;
                // if ((!lanlink.active&&speedhack) || (lanlink.speed&&IsLinkConnected()))tmout = 16;
                if (rfu_state != RFU_INIT) {
                    if (rfu_cmd == 0x24 || rfu_cmd == 0x25 || rfu_cmd == 0x35) {
                        //c_s.Lock();
                        ok = linkmem->rfu_signal[vbaid] && linkmem->rfu_q[vbaid] > 1 && rfu_qsend > 1;
                        //c_s.Unlock();
                        if (ok && (GetTickCount() - rfu_lasttime) < (uint32_t)linktimeout) {
                            return false;
                        }
                        if (linkmem->rfu_q[vbaid] < 2 || rfu_qsend > 1) {
                            rfu_cansend = true;
                            //c_s.Lock();
                            linkmem->rfu_q[vbaid] = 0;
                            linkmem->rfu_qid[vbaid] = 0;
                            //c_s.Unlock();
                        }
                        rfu_buf = 0x80000000;
                    } else {

                        if (((rfu_cmd == 0x11 || rfu_cmd == 0x1a || rfu_cmd == 0x26) && (GetTickCount() - rfu_lasttime) < 16) || ((rfu_cmd == 0xa5 || rfu_cmd == 0xb5) && (GetTickCount() - rfu_lasttime) < 16) || ((rfu_cmd == 0xa7 || rfu_cmd == 0xb7) && (GetTickCount() - rfu_lasttime) < (uint32_t)linktimeout)) {
                            //c_s.Lock();
                            ok = (linkmem->rfu_listfront[vbaid] != linkmem->rfu_listback[vbaid]);
                            //c_s.Unlock();
                            if (!ok)
                                for (int i = 0; i < linkmem->numgbas; i++)
                                    if (i != vbaid)
                                        if (linkmem->rfu_q[i] && (linkmem->rfu_qid[i] & (1 << vbaid))) {
                                            ok = true;
                                            break;
                                        }
                            if (!linkmem->rfu_signal[vbaid])
                                ok = true;
                            if (!ok) {
                                return false;
                            }
                        }
                        if (rfu_cmd == 0xa5 || rfu_cmd == 0xa7 || rfu_cmd == 0xb5 || rfu_cmd == 0xb7 || rfu_cmd == 0xee)
                            rfu_polarity = 1;
                        if (rfu_cmd == 0xa5 || rfu_cmd == 0xa7)
                            rfu_cmd = 0x28;
                        else if (rfu_cmd == 0xb5 || rfu_cmd == 0xb7)
                            rfu_cmd = 0x36;

                        if (READ32LE(&LinkIoMem()[COMM_SIODATA32_L]) == 0x80000000)
                            rfu_buf = 0x99660000 | (rfu_qrecv_broadcast_data_len << 8) | rfu_cmd;
                        else
                            rfu_buf = 0x80000000;
                    }
                    rfu_waiting = false;
                }
            }
            UPDATE_REG(COMM_SIODATA32_L, (uint16_t)rfu_buf);
            UPDATE_REG(COMM_SIODATA32_H, rfu_buf >> 16);
        }
    }
    return true;
}

// Pacing of an adapter session over IPC. The adapter's emulation has no
// clock of its own between the games: each runs free and waits for the
// other's data by wall time, so while one stopped (paused, a window
// dragged, a process starved of CPU) the other's game went on and its RFU
// library gave the session up after a few hundred milliseconds, and two
// games running unthrottled drifted apart by however much emulated time a
// wait burned on either side, piling one's packets up in the other's queue.
// So the games of a room run in step, as the cable's do (UpdateCableIPC):
// one that is more than kRfuIpcLeadTicks of emulated time ahead of a member
// holds until that member catches up, and a stopped member stops the rest.
// Their progress is counted from where each one's clock stood when the
// room took its members, which the host alone records (rfu_pace_base):
// with one baseline for all, one game's lead is the other's lag, so two
// cannot both hold for each other.
static constexpr int32_t kRfuIpcLeadTicks = 2 * (TICKS_PER_SECOND / 60);
uint32_t rfu_ipc_unpublished = 0;
uint8_t rfu_ipc_room = 0; // the members the host last recorded

// The host's side: record the room's members and their clocks whenever
// they change.
void RfuIpcHostRecord()
{
    if (!rfu_ishost) {
        // Only a host writes the room; one that stopped hosting closes it.
        if (rfu_ipc_room && linkmem->rfu_pace_mask == rfu_ipc_room)
            linkmem->rfu_pace_mask = 0;
        rfu_ipc_room = 0;
        return;
    }
    uint8_t room = 0;
    for (int i = 0; i < 4; i++)
        if (i != vbaid && (linkmem->linkflags & (1 << i))
            && (linkmem->rfu_is_host[vbaid] & (1 << i)))
            room |= (uint8_t)(1 << i);
    if (room)
        room |= (uint8_t)(1 << vbaid);
    // The shared room is checked as well: a new session (InitIPC) starts
    // with none, whatever this process recorded in the last.
    if (room == rfu_ipc_room && linkmem->rfu_pace_mask == room)
        return;
    rfu_ipc_room = room;
    linkmem->rfu_pace_mask = 0; // while the bases change
    for (int i = 0; i < 4; i++)
        if (room & (1 << i))
            linkmem->rfu_pace_base[i] = linkmem->core_clock[i];
    linkmem->rfu_pace_mask = room;
}

// How far this game is ahead of the room's member furthest behind, in
// ticks (0 when it is in no room, or no one is behind).
int32_t RfuIpcLead()
{
    const uint8_t room = linkmem->rfu_pace_mask;
    if (!(room & (1 << vbaid)))
        return 0;
    const int32_t mine = (int32_t)(linkmem->core_clock[vbaid]
        - linkmem->rfu_pace_base[vbaid]);
    int32_t lead = 0;
    for (int i = 0; i < 4; i++) {
        if (i == vbaid || !(room & (1 << i))
            || !(linkmem->linkflags & (1 << i)))
            continue;
        const int32_t theirs = (int32_t)(linkmem->core_clock[i]
            - linkmem->rfu_pace_base[i]);
        if (mine - theirs > lead)
            lead = mine - theirs;
    }
    return lead;
}

void RfuIpcPace(int ticks)
{
    rfu_ipc_unpublished += (uint32_t)ticks;
    if (rfu_ipc_unpublished < kClockPublishTicks && !transfer_direction)
        return;
    linkmem->core_clock[vbaid] += rfu_ipc_unpublished;
    rfu_ipc_unpublished = 0;
    RfuIpcHostRecord();
    if (RfuIpcLead() <= kRfuIpcLeadTicks)
        return;
    int dry = 0;
    while (!LinkIsClosing() && RfuIpcLead() > kRfuIpcLeadTicks) {
        if (link_doorbell_self >= 0 && link_doorbell[link_doorbell_self] != NULL)
            WaitForSingleObject(link_doorbell[link_doorbell_self], 1);
        else {
#ifdef _WIN32
            Sleep(1);
#else
            struct timespec ts = { 0, 1000 * 1000 };
            nanosleep(&ts, NULL);
#endif
        }
        if (wait_hook)
            wait_hook();
        // The host may have left the room or closed the session while we
        // wait: RfuIpcLead() reads the room afresh. Every ~2 s make sure
        // the members we wait on still exist.
        if (++dry >= 2048) {
            dry = 0;
            const uint8_t room = linkmem->rfu_pace_mask;
            bool alive = false;
            for (int i = 0; i < 4; i++)
                if (i != vbaid && (room & (1 << i)) && LinkPeerAlive(i))
                    alive = true;
            if (!alive)
                break;
        }
    }
}

void UpdateRFUIPC(int ticks)
{
    RfuIpcPace(ticks);
    if (rfu_enabled) {
        rfu_transfer_end -= ticks;

        if (LinkRFUUpdate()) {
            if (transfer_direction && rfu_transfer_end <= 0) {
                transfer_direction = 0;
                uint16_t value = READ16LE(&LinkIoMem()[COMM_SIOCNT]);
                RfuTrace("ipc st=%d  in=%08X cnt=%04X cmd=%02X pol=%d done",
                    rfu_state, READ32LE(&LinkIoMem()[COMM_SIODATA32_L]), value,
                    rfu_cmd, rfu_polarity);
                if (value & 0x4000) {
                    g_linkGBA->CPURaiseSioIRQ();
                }

                //if (rfu_polarity) value ^= 4;
                value &= 0xfffb;
                value |= (value & 1) << 2; //this will automatically set the correct polarity, even w/o rfu_polarity since the game will be the one who change the polarity instead of the adapter

                //UPDATE_REG(COMM_SIOCNT, READ16LE(&g_ioMem[COMM_SIOCNT]) & 0xff7f);
                UPDATE_REG(COMM_SIOCNT, (value & 0xff7f) | 0x0008); //Start bit.7 reset, SO bit.3 set automatically upon transfer completion?
                //log("SIOn32 : %04X %04X  %08X  (VCOUNT = %d) %d %d\n", READ16LE(&g_ioMem[COMM_RCNT]), READ16LE(&g_ioMem[COMM_SIOCNT]), READ32LE(&g_ioMem[COMM_SIODATA32_L]), VCOUNT);
            }
            return;
        }
    }
}

// The Game Boy link over IPC: each side's slot (linkcmd/linkdata[linkid]) is
// its outbox, holding one frame until the other side takes it (and clears
// the command). The frames are the socket link's (see kGBFrameRequest): the
// command's high byte is the kind, its low byte the sequence number, and
// linkdata the byte. Kind-less, a reply a timed-out exchange left behind
// was taken for the next exchange's, and two games clocking at once each
// took the other's byte.
uint8_t gb_ipc_seq = 0;

// Two games clocking at once shift in nothing from each other, and two
// emulators started together can clock in the same moments every time:
// Pokémon Crystal's Cable Club desk tries every frame from the same point
// of the frame, and the two never met. As on a socket (GBLinkExchange),
// the first player's transfer wins: the second keeps its request, and its
// game takes it the next time it listens, which the first waits for.
struct {
    bool kept;
    uint8_t seq, data, gap;
    uint32_t at; // GetTickCount() when it was kept
} gb_ipc_kept = {};

// The clocking side's spacing (see gb_spacing) in a request's linkdata
// high byte, in kGBGapUnit half cycles.
uint8_t GBIpcGap()
{
    const uint32_t units = GBSinceTransfer() / kGBGapUnit;
    return (uint8_t)(units > 255 ? 255 : units);
}

bool GBIpcSpaced(uint8_t gap)
{
    return GBSinceTransfer() >= (uint32_t)gap * kGBGapUnit;
}

void gbInitLinkIPC()
{
    gb_flags.waiting = false;
    gb_flags.first_time = true;
    linkmem->linkcmd[linkid] = 0;
    linkmem->linkdata[linkid] = 0xff;
    gb_ipc_seq = 0;
    gb_ipc_kept.kept = false;
    GBTransferDone();
}

// Put a frame in our outbox once the other side has taken the last one;
// false if it has not by `deadline` (GetTickCount()).
bool GBIpcPut(uint8_t kind, uint8_t seq, uint8_t data, uint32_t deadline,
    uint8_t gap = 0)
{
    while (linkmem->linkcmd[linkid]) {
        if ((int32_t)(GetTickCount() - deadline) >= 0)
            return false;
        WaitForSingleObject(linksync[linkid], 1);
        ResetEvent(linksync[linkid]);
    }
    linkmem->linkdata[linkid] = (uint16_t)(data | (gap << 8));
    // The byte first: the other side reads it once it sees the command, and
    // an ARM processor may show it the two in the other order.
    const uint16_t cmd = (uint16_t)((kind << 8) | seq);
#if defined(_MSC_VER)
    _InterlockedExchange16((volatile short*)&linkmem->linkcmd[linkid], (short)cmd);
#else
    __atomic_store_n(&linkmem->linkcmd[linkid], cmd, __ATOMIC_RELEASE);
#endif
    SetEvent(linksync[linkid]);
    return true;
}

// Empty an outbox that still holds `cmd`: false if the other side got to
// it first. Taking and withdrawing a frame are one step, so a request is
// either taken or withdrawn (see gbStartLinkIPC), never both.
static bool GBIpcClear(uint16_t* box, uint16_t cmd)
{
#if defined(_MSC_VER)
    return (uint16_t)_InterlockedCompareExchange16((volatile short*)box, 0,
               (short)cmd) == cmd;
#else
    return __atomic_compare_exchange_n(box, &cmd, (uint16_t)0, false,
        __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
#endif
}

// Take the frame in the other side's outbox, if there is one: with
// `spaced`, a request only once this game has run the clocking game's gap.
bool GBIpcTake(uint8_t* kind, uint8_t* seq, uint8_t* data,
    uint8_t* gap = nullptr, bool spaced = false)
{
    uint16_t* box = &linkmem->linkcmd[1 - linkid];
#if defined(_MSC_VER)
    const uint16_t cmd = *(volatile uint16_t*)box;
    _ReadBarrier();
#else
    const uint16_t cmd = __atomic_load_n(box, __ATOMIC_ACQUIRE);
#endif
    if (!cmd)
        return false;
    const uint16_t d = linkmem->linkdata[1 - linkid];
    if (spaced && (uint8_t)(cmd >> 8) == kGBFrameRequest
        && !GBIpcSpaced((uint8_t)(d >> 8)))
        return false;
    if (!GBIpcClear(box, cmd))
        return false; // withdrawn
    *kind = (uint8_t)(cmd >> 8);
    *seq = (uint8_t)cmd;
    *data = (uint8_t)d;
    if (gap)
        *gap = (uint8_t)(d >> 8);
    SetEvent(linksync[1 - linkid]);
    return true;
}

uint8_t gbStartLinkIPC(uint8_t b) //used on internal clock
{
    uint8_t dat = 0xff; // what a clocked transfer shifts in with no listener
    gba_link_enabled = true;
    rfu_enabled = false;

    if (GetLinkMode() != LINK_GAMEBOY_IPC)
        return dat;

    uint32_t deadline = GetTickCount() + (uint32_t)linktimeout;
    const uint8_t seq = ++gb_ipc_seq;
    gb_flags.waiting = false;
    if (GBIpcPut(kGBFrameRequest, seq, b, deadline, GBIpcGap())) {
        // Busy answers owed to the other side's requests (it clocked too),
        // sent as our outbox frees up.
        int busy_owed = -1;
        bool deadline_extended = false;
        for (;;) {
            if (busy_owed >= 0 && !linkmem->linkcmd[linkid]) {
                GBIpcPut(kGBFrameBusy, (uint8_t)busy_owed, 0xff, deadline);
                busy_owed = -1;
            }
            uint8_t kind, fseq, fdata, fgap;
            if (GBIpcTake(&kind, &fseq, &fdata, &fgap)) {
                if (kind == kGBFrameReply && fseq == seq) {
                    dat = fdata;
                    gb_exchange_answered = true;
                    break;
                }
                if (kind == kGBFrameBusy && fseq == seq)
                    break; // it was clocking too: nothing for either
                if (kind == kGBFrameRequest) {
                    if (linkid == 0) {
                        busy_owed = fseq;
                    } else {
                        // Its transfer wins (see gb_ipc_kept): ours gets
                        // busy, and our game answers it when it listens.
                        gb_ipc_kept.kept = true;
                        gb_ipc_kept.seq = fseq;
                        gb_ipc_kept.data = fdata;
                        gb_ipc_kept.gap = fgap;
                        gb_ipc_kept.at = GetTickCount();
                    }
                }
                continue; // anything else is too late for its exchange
            }
            if ((int32_t)(GetTickCount() - deadline) >= 0) {
                // No answer in time: the transfer shifts in nothing, unless
                // the other side has taken our byte, which it answers right
                // away. Given up on then, its game had our byte and ours
                // 0xff, and a block transfer came out a byte short (Pokémon
                // Crystal's trade, on a loaded machine).
                if (GBIpcClear(&linkmem->linkcmd[linkid],
                        (uint16_t)((kGBFrameRequest << 8) | seq)))
                    break;
                if (deadline_extended)
                    break;
                deadline += (uint32_t)linktimeout;
                deadline_extended = true;
            }
            WaitForSingleObject(linksync[1 - linkid], 1);
            ResetEvent(linksync[1 - linkid]);
        }
    }
    GBTransferDone();

    gb_flags.first_time = dat == 0xff;
    return dat;
}

uint16_t gbLinkUpdateIPC(uint8_t b, int gbSerialOn) //used on external clock
{
    uint8_t dat = b;
    bool recvd = false;

    gba_link_enabled = true;
    rfu_enabled = false;

    if (gbSerialOn && GetLinkMode() == LINK_GAMEBOY_IPC) {
        // Poll: take the other side's request if it has clocked one, and
        // otherwise let this console run on, as a real one does while it
        // waits for the other's clock. Waiting here for it, at every serial
        // tick with a transfer armed, froze this console's time while the
        // other's ran on, and Pokémon Crystal's Cable Club check-in left the
        // listener waiting for a byte it had been overrun on. Replies and
        // busy answers that come now are too late for our own exchanges.
        if (gb_ipc_kept.kept) {
            // The other side waits for it until its timeout; one older
            // than that has been given up on, and its byte is not ours.
            if ((uint32_t)(GetTickCount() - gb_ipc_kept.at) >= (uint32_t)linktimeout) {
                gb_ipc_kept.kept = false;
            } else if (GBIpcSpaced(gb_ipc_kept.gap)) {
                gb_ipc_kept.kept = false;
                dat = gb_ipc_kept.data;
                recvd = true;
                GBIpcPut(kGBFrameReply, gb_ipc_kept.seq, b,
                    GetTickCount() + (uint32_t)linktimeout);
            }
        }
        uint8_t kind, seq, fdata;
        while (!recvd && !gb_ipc_kept.kept
               && GBIpcTake(&kind, &seq, &fdata, nullptr, true)) {
            if (kind != kGBFrameRequest)
                continue;
            dat = fdata;
            recvd = true;
            GBIpcPut(kGBFrameReply, seq, b,
                GetTickCount() + (uint32_t)linktimeout);
        }
        if (recvd)
            GBTransferDone();
        gb_flags.waiting = !recvd;
        if (dat == 0xff)
            gb_flags.first_time = true;
    }
    return ((dat << 8) | (recvd ? 1 : 0));
}

// ---- The Four Player Adapter on the same-machine link -----------------------
//
// Every game runs the adapter by its own time, from the packet it was at as
// the game joined on. A packet's replies go into the shared memory as it
// ends, and the last of them moves the adapter there on; a game that comes to
// the next packet's first byte waits until then, as on the GBA's cable
// (WaitForLinkToken()): the games stay within a packet of each other, and
// what each gets depends on nothing but their emulated time.

bool gb_adapter_ = false;        // the link is one (SetLinkGBAdapter())
bool gb4_joined_ = false;        // this game is on it
int64_t gb4_time_ = 0;           // this game's, in 16.78 MHz ticks
uint32_t gb4_packet_ = 0;        // the packet gb4_port_ is in
GbFourPlayerPort gb4_port_{};

bool GbAdapterActive()
{
    return gb4_joined_ && GetLinkMode() == LINK_GAMEBOY_IPC && linkmem;
}

// Moves the adapter on once everyone's reply is in. Under the lock.
void GbAdapterAdvance()
{
    const uint8_t present = linkmem->gb4_present;
    if (!present || (linkmem->gb4_ready & present) != present)
        return;
    linkmem->gb4_adapter.Next(linkmem->gb4_replies);
    linkmem->gb4_packet++;
    linkmem->gb4_ready = 0;
    for (int i = 0; i < 4; i++)
        if (i != linkid && (present & (1 << i)))
            SetEvent(linksync[i]);
}

// The players who have left, or whose process is gone, take no more part.
// Under the lock.
void GbAdapterLeave(uint8_t gone)
{
    linkmem->gb4_present &= (uint8_t)~gone;
    for (int i = 0; i < 4; i++)
        if (gone & (1 << i))
            memset(&linkmem->gb4_replies[i], 0, sizeof(linkmem->gb4_replies[i]));
    GbAdapterAdvance();
}

void GbAdapterJoin()
{
    LinkMemGuard guard(this);
    gb4_joined_ = true;
    gb4_port_.Reset(gb4_time_);
    gb4_port_.adapter = linkmem->gb4_adapter;
    gb4_packet_ = linkmem->gb4_packet;
    linkmem->gb4_present |= (uint8_t)(1 << linkid);
    linkmem->gb4_ready &= (uint8_t)~(1 << linkid);
}

// Waits for the packet after this game's; false: the link is closing.
bool GbAdapterWait()
{
    const uint32_t begun = GetTickCount();
    uint32_t probed = begun, hooked = begun;
    for (;;) {
        {
            LinkMemGuard guard(this);
            if (linkmem->gb4_packet != gb4_packet_) {
                gb4_packet_ = linkmem->gb4_packet;
                gb4_port_.TakeAdapter(linkmem->gb4_adapter);
                return true;
            }
        }
        if (LinkIsClosing())
            return false;
        const uint32_t now = GetTickCount();
        if (now - hooked >= 10) {
            hooked = now;
            if (wait_hook)
                wait_hook();
        }
        if (now - probed >= (uint32_t)kPeerAliveProbeMs) {
            probed = now;
            uint8_t gone = 0;
            for (int i = 0; i < 4; i++)
                if (i != linkid && (linkmem->gb4_present & (1 << i)) && !LinkPeerAlive(i))
                    gone |= (uint8_t)(1 << i);
            if (gone) {
                LinkMemGuard guard(this);
                GbAdapterLeave(gone);
            }
        }
        WaitForSingleObject(linksync[linkid], 1);
        ResetEvent(linksync[linkid]);
    }
}

bool GbAdapterTick(int half_cycles, bool listening, uint8_t b, uint8_t* out)
{
    gb4_time_ += half_cycles * 8;
    if (gb4_time_ < gb4_port_.NextByte())
        return false;
    if (gb4_port_.NeedsReplies() && !GbAdapterWait())
        return false;
    if (gb4_port_.Clock(linkid, listening, b, out)) {
        LinkMemGuard guard(this);
        linkmem->gb4_replies[linkid] = gb4_port_.reply;
        linkmem->gb4_ready |= (uint8_t)(1 << linkid);
        GbAdapterAdvance();
    }
    if (listening)
        LinkObserveGB(LINK_OBSERVED_GB_RECEIVE, b, *out, true);
    return listening;
}

void CloseIPC()
{
    // Nothing to do when InitIPC never succeeded -- its error paths clean
    // up after themselves, and the last-one-out logic below must not run
    // with no session attached: it would unlink a live session's objects
    // out from under its members.
    if (linkmem == NULL)
        return;

#if (defined __WIN32__ || defined _WIN32)
    // The whole teardown, so a starting instance sees the session either
    // whole or gone (see LinkInitLock).
    LinkInitLock init_lock(LinkInitLockName());
#endif

    VBAM_MAYBE_UNUSED int f = 0;
    {
        // Clearing our slot and recomputing the peer count is a
        // read-modify-write on the shared topology; serialize it.
        LinkMemGuard guard(this);
        f = linkmem->linkflags;
        f &= ~(1 << linkid);
        linkmem->linkflags = (uint8_t)f;
        // Stop driving GP pins for the peers that remain.
        linkmem->gp_rcnt[linkid] = 0;
        if (gb4_joined_)
            GbAdapterLeave((uint8_t)(1 << linkid));
        gb4_joined_ = false;
        // numgbas is (highest still-connected slot) + 1. The old loop
        // wrote "for (i = 0; i < n; i--)", which decrements i in a "< n"
        // test -- it never scanned and left numgbas stale, corrupting the
        // topology seen by the peers that remained.
        int highest = 0;
        for (int i = 0; i < 4; i++)
            if (f & (1 << i))
                highest = i + 1;
        linkmem->numgbas = (uint8_t)highest;
    }

    // Retire our liveness token only after the flag above is cleared, so
    // no probe can see "flag set, process gone" during a clean close.
    LinkAliveRelease();

    for (int i = 0; i < 4; i++) {
        if (linksync[i] != NULL) {
#if (defined __WIN32__ || defined _WIN32)
            ReleaseSemaphore(linksync[i], 1, NULL);
            CloseHandle(linksync[i]);
#elif defined(VBAM_LINK_FILE_SHM)
            // Owned by the shared mapping, which LinkFileShmClose()
            // unmaps below, so there is nothing to close or unlink. Don't
            // post either: the count is visible to every peer still in the
            // session, and a stray token there reads as a completed
            // transfer. Peers notice us leaving via linkflags, and every
            // wait on these is bounded by linktimeout anyway.
#elif defined(VBAM_LINK_NO_IPC)
            // Never opened (InitIPC() refuses to start a session).
#else
            // Wake a peer blocked on this semaphore now rather than after
            // its full linktimeout (mirrors the Win32 branch); the master's
            // pre-start drain reclaims the stray token.
            link_sem_post(linksync[i]);
            sem_close(linksync[i]);
#endif
            linksync[i] = NULL;
        }
        // The doorbells were never closed here, which kept their objects
        // alive (Windows) and leaked a descriptor and, until the next
        // session in the namespace, the name (POSIX) on every close.
        if (link_doorbell[i] != NULL) {
#if (defined __WIN32__ || defined _WIN32)
            CloseHandle(link_doorbell[i]);
#elif !defined(VBAM_LINK_FILE_SHM) && !defined(VBAM_LINK_NO_IPC)
            sem_close(link_doorbell[i]);
#endif
            link_doorbell[i] = NULL;
        }
    }
    link_doorbell_self = -1;

    // Tear down the structural lock; name unlinking is the last-one-out
    // block's job below.
#if (defined __WIN32__ || defined _WIN32)
    if (linkmem_lock != NULL) {
        CloseHandle(linkmem_lock);
        linkmem_lock = NULL;
    }
#elif defined(VBAM_LINK_FILE_SHM) || defined(VBAM_LINK_NO_IPC)
    // Part of the shared mapping (or never opened); just forget it.
    linkmem_lock = LINK_SEM_FAILED;
#else
    if (linkmem_lock != LINK_SEM_FAILED) {
        sem_close(linkmem_lock);
        linkmem_lock = LINK_SEM_FAILED;
    }
#endif

#if (defined __WIN32__ || defined _WIN32)
    CloseHandle(mmf);
    UnmapViewOfFile(linkmem);
    mmf = NULL;
    linkmem = NULL;
#elif defined(VBAM_LINK_FILE_SHM)
    // Unmaps the segment and, if we turn out to be the last participant,
    // removes the backing file. That check is a lock probe rather than the
    // linkflags test used above, so a session whose other members crashed
    // without clearing their flags still gets cleaned up.
    linkmem = NULL;
    LinkFileShmClose();
#elif defined(VBAM_LINK_NO_IPC)
    linkmem = NULL;
#else
    munmap(linkmem, sizeof(LINKDATA));
    linkmem = NULL;
    if (mmf >= 0)
        close(mmf);
    mmf = -1;

    // Last-one-out cleanup keys off the flock liveness probe rather than
    // linkflags: a crashed peer leaves its flag bit set (yet nobody is
    // alive, so the objects must go), while a live peer whose bit was
    // cleared by a drop must not have its session unlinked from under it.
    {
        LinkInitLock init_lock(LinkLockFilePath(".init"));
        bool last_out;
        if (link_liveness_fd >= 0) {
            // Drop our shared lock first; flock lock upgrades are not
            // atomic, so probe with a fresh descriptor instead.
            close(link_liveness_fd);
            link_liveness_fd = -1;
            last_out = false;
            int probe = open(LinkLockFilePath(".flock").c_str(), O_RDWR | O_CLOEXEC);
            if (probe >= 0) {
                last_out = (flock(probe, LOCK_EX | LOCK_NB) == 0);
                close(probe);
            }
        } else {
            last_out = !(f & 0xf); // degraded fallback (no lock file)
        }
        if (last_out) {
            shm_unlink(LinkShmName().c_str());
            for (int i = 0; i < 4; i++) {
                sem_unlink(LinkSemName(i).c_str());
                sem_unlink(LinkDoorbellName(i).c_str());
            }
            sem_unlink(LinkLockSemName().c_str());
            // And the lock files, which only the holder of ".init" may
            // delete (see LinkLockFileAcquire); ".init" itself goes last.
            if (init_lock.held()) {
                unlink(LinkLockFilePath(".flock").c_str());
                for (int i = 0; i < 4; i++)
                    unlink(LinkAliveFilePath(i).c_str());
                init_lock.Unlink();
            }
        }
    }
#endif

    // Don't leak an in-progress transfer into a later InitLink().
    ResetNormal();
    transfer_direction = 0;
    numtransfers = 0;
    linktime = 0;
    GpResetState();
}

// ---------------------------------------------------------------------------
// The rollback link (internal/linkRollback.h). After the streams: it uses one.
bool rollback_enabled = false; // the server offers it
bool client_rollback = false;  // client: the server's banner said "rollback"
std::unique_ptr<LinkRollback> rollback_;
// What it is, by the link's type.
LinkRollbackCable* rollback_cable_ = nullptr;
LinkRollbackGB* rollback_gb_ = nullptr;
LinkRollbackGB4* rollback_gb4_ = nullptr;
LinkRollbackRfu* rollback_rfu_ = nullptr;
// The game on it, and what runs a frame of it.
Emulator* rollback_emu_ = nullptr;
LinkRollback::RunFrameFn rollback_run_;

// ---- The Wireless Adapter on it (internal/linkRollbackRfu.h) ----

// The adapter's own state, but for the queues.
template <typename Visit>
void RfuEachField(Visit visit)
{
    visit(rfu_data.rfu_proto);
    visit(rfu_data.rfu_qid);
    visit(rfu_data.rfu_q);
    visit(rfu_data.rfu_signal);
    visit(rfu_data.rfu_is_host);
    visit(rfu_data.rfu_reqid);
    visit(rfu_data.rfu_clientidx);
    visit(rfu_data.rfu_linktime);
    visit(rfu_data.rfu_broadcastdata);
    visit(rfu_data.rfu_gdata);
    visit(rfu_data.rfu_state);
    visit(rfu_data.rfu_listfront);
    visit(rfu_data.rfu_listback);
    visit(rfu_cmd);
    visit(rfu_qsend);
    visit(rfu_qrecv_broadcast_data_len);
    visit(rfu_state);
    visit(rfu_polarity);
    visit(rfu_counter);
    visit(rfu_masterq);
    visit(rfu_transfer_end);
    visit(numtransfers);
    visit(rfu_last_broadcast_time);
    visit(rfu_masterdata);
    visit(rfu_enabled);
    visit(rfu_initialized);
    visit(rfu_waiting);
    visit(rfu_qsend2);
    visit(rfu_cmd2);
    visit(rfu_lastcmd);
    visit(rfu_lastcmd2);
    visit(rfu_id);
    visit(rfu_idx);
    visit(gbaid);
    visit(gbaidx);
    visit(rfu_ishost);
    visit(rfu_cansend);
    visit(rfu_lasttime);
    visit(rfu_buf);
    visit(PrevVAL);
    visit(PrevCOM);
    visit(PrevDAT);
    visit(rfu_numclients);
    visit(rfu_curclient);
    visit(rfu_clientlist);
    visit(rfu_socket_waited);
    visit(linktime);
    visit(transfer_direction);
}

void RfuPutRecord(std::vector<uint8_t>& out, const rfu_datarec& rec)
{
    RollbackPut<uint8_t>(out, rec.len);
    RollbackPut<uint8_t>(out, rec.gbaid);
    for (int i = 0; i < rec.len; i++)
        RollbackPut<uint32_t>(out, rec.data[i]);
}

bool RfuGetRecord(const uint8_t*& p, const uint8_t* end, rfu_datarec& rec)
{
    if (end - p < 2)
        return false;
    rec.len = RollbackGet<uint8_t>(p);
    rec.gbaid = RollbackGet<uint8_t>(p);
    if (end - p < rec.len * 4)
        return false;
    for (int i = 0; i < rec.len; i++)
        rec.data[i] = RollbackGet<uint32_t>(p);
    return true;
}

// The records of a queue that count: from the front for this player's, all
// since the last exchange for another's.
int RfuQueueStart(int queue) const { return queue == linkid ? rfu_data.rfu_listfront[queue] : 0; }

void RfuSaveState(std::vector<uint8_t>& out)
{
    RfuEachField([&out](auto& field) {
        const auto* p = reinterpret_cast<const uint8_t*>(&field);
        out.insert(out.end(), p, p + sizeof field);
    });
    for (int q = 0; q < rfu_data.numgbas; q++)
        for (uint8_t i = (uint8_t)RfuQueueStart(q); i != rfu_data.rfu_listback[q]; i++)
            RfuPutRecord(out, rfu_data.rfu_datalist[q][i]);
}

void RfuLoadState(const uint8_t* p, size_t size)
{
    const uint8_t* const end = p + size;
    RfuEachField([&p, end](auto& field) {
        if ((size_t)(end - p) >= sizeof field)
            memcpy(&field, p, sizeof field);
        p += std::min<size_t>(sizeof field, (size_t)(end - p));
    });
    for (int q = 0; q < rfu_data.numgbas; q++)
        for (uint8_t i = (uint8_t)RfuQueueStart(q); i != rfu_data.rfu_listback[q]; i++)
            if (!RfuGetRecord(p, end, rfu_data.rfu_datalist[q][i]))
                return;
}

// What the others see of this player's adapter: whether it hosts, the room
// it asked to join and those it has, its clients' places, its room's name;
// and the data for each. (What the link mode's exchanges carry, but for the
// parts of others' that those pass on.)
void RfuCollect(std::vector<uint8_t>& state, std::vector<uint8_t>& data)
{
    const int players = rfu_data.numgbas;
    RollbackPut<uint8_t>(state, rfu_ishost ? 1 : 0);
    RollbackPut<uint16_t>(state, rfu_data.rfu_reqid[linkid]);
    uint8_t joined = 0;
    for (int i = 0; i < players; i++)
        if (i != linkid && (rfu_data.rfu_is_host[i] & (1 << linkid)))
            joined |= (uint8_t)(1 << i);
    RollbackPut<uint8_t>(state, joined);
    for (int i = 0; i < 4; i++)
        RollbackPut<uint16_t>(state, rfu_data.rfu_clientidx[i]);
    for (int i = 0; i <= kRfuBroadcastPayloadWords; i++)
        RollbackPut<uint32_t>(state,
            rfu_data.rfu_broadcastdata[linkid][0] ? rfu_data.rfu_broadcastdata[linkid][i] : 0);

    // A host's data is the same for all: once, with who it is for.
    uint8_t done = 0;
    for (int q = 0; q < players; q++) {
        const int count = rfu_data.rfu_listback[q];
        if (q == linkid || !count || (done & (1 << q)))
            continue;
        std::vector<uint8_t> records;
        for (int i = 0; i < count; i++)
            RfuPutRecord(records, rfu_data.rfu_datalist[q][i]);
        uint8_t to = (uint8_t)(1 << q);
        for (int other = q + 1; other < players; other++) {
            if (other == linkid || rfu_data.rfu_listback[other] != count)
                continue;
            std::vector<uint8_t> same;
            for (int i = 0; i < count; i++)
                RfuPutRecord(same, rfu_data.rfu_datalist[other][i]);
            if (same == records)
                to |= (uint8_t)(1 << other);
        }
        done |= to;
        RollbackPut<uint8_t>(data, to);
        RollbackPut<uint8_t>(data, (uint8_t)count);
        data.insert(data.end(), records.begin(), records.end());
    }
    for (int q = 0; q < players; q++)
        if (q != linkid)
            rfu_data.rfu_listback[q] = 0;
}

void RfuTakeState(int from, const std::vector<uint8_t>& state)
{
    if (state.size() != 1 + 2 + 1 + 4 * 2 + (kRfuBroadcastPayloadWords + 1) * 4u)
        return;
    const uint8_t* p = state.data();
    const bool host = RollbackGet<uint8_t>(p) != 0;
    rfu_data.rfu_reqid[from] = RollbackGet<uint16_t>(p);
    const uint8_t joined = RollbackGet<uint8_t>(p);
    for (int i = 0; i < rfu_data.numgbas; i++) {
        if (i == from)
            continue;
        const uint8_t bit = (uint8_t)(1 << from);
        rfu_data.rfu_is_host[i] = (uint8_t)((rfu_data.rfu_is_host[i] & ~bit) | (joined & (1 << i) ? bit : 0));
    }
    for (int i = 0; i < 4; i++) {
        const uint16_t place = RollbackGet<uint16_t>(p);
        // Its clients' places are a host's to say: this player's, in its room.
        if (host && i == linkid && rfu_data.rfu_reqid[linkid] == (from << 3) + 0x61f1)
            rfu_data.rfu_clientidx[i] = place;
    }
    for (int i = 0; i <= kRfuBroadcastPayloadWords; i++)
        rfu_data.rfu_broadcastdata[from][i] = RollbackGet<uint32_t>(p);
}

void RfuTakeData(int from, const uint8_t* p, size_t size)
{
    const uint8_t* const end = p + size;
    while (end - p >= 2) {
        const uint8_t to = RollbackGet<uint8_t>(p);
        const int count = RollbackGet<uint8_t>(p);
        for (int i = 0; i < count; i++) {
            rfu_datarec rec = {};
            if (!RfuGetRecord(p, end, rec))
                return;
            if (rec.gbaid >= rfu_data.numgbas)
                rec.gbaid = (uint8_t)from;
            uint8_t& back = rfu_data.rfu_listback[linkid];
            // (A game that has stopped receiving: RFUTakeRecords().)
            if (!(to & (1 << linkid)) || (uint8_t)(back + 1) == rfu_data.rfu_listfront[linkid])
                continue;
            rfu_data.rfu_datalist[linkid][back] = rec;
            back++;
        }
    }
}

// The connections are up, and the rollback link's from here on.
void BeginRollback(int player, const std::vector<LinkStream*>& streams)
{
    EndRollback();
    const int players = lanlink.numslaves + 1;
    if (linkDriver->mode == LINK_GAMEBOY_SOCKET && players > 2) {
        auto gb = std::make_unique<LinkRollbackGB4>(player, players, streams);
        rollback_gb4_ = gb.get();
        rollback_ = std::move(gb);
    } else if (linkDriver->mode == LINK_GAMEBOY_SOCKET) {
        auto gb = std::make_unique<LinkRollbackGB>(player, streams);
        rollback_gb_ = gb.get();
        rollback_ = std::move(gb);
    } else if (linkDriver->mode == LINK_RFU_SOCKET) {
        LinkRollbackRfu::Adapter adapter;
        adapter.save = [this](std::vector<uint8_t>& out) { RfuSaveState(out); };
        adapter.load = [this](const uint8_t* p, size_t size) { RfuLoadState(p, size); };
        adapter.collect = [this](std::vector<uint8_t>& state, std::vector<uint8_t>& data) {
            RfuCollect(state, data);
        };
        adapter.take_state = [this](int from, const std::vector<uint8_t>& state) { RfuTakeState(from, state); };
        adapter.take_data = [this](int from, const uint8_t* p, size_t size) { RfuTakeData(from, p, size); };
        rfu_data.numgbas = (uint8_t)players;
        auto rfu = std::make_unique<LinkRollbackRfu>(player, players, streams, std::move(adapter));
        rollback_rfu_ = rfu.get();
        rollback_ = std::move(rfu);
    } else {
        auto cable = std::make_unique<LinkRollbackCable>(player, players, streams);
        rollback_cable_ = cable.get();
        rollback_ = std::move(cable);
    }
    rollback_->set_frame_hook(rollback_hook);
    CableTrace("handshake: rollback link, player %d of %d", player + 1, players);
}

void EndRollback()
{
    rollback_.reset();
    rollback_cable_ = nullptr;
    rollback_gb_ = nullptr;
    rollback_gb4_ = nullptr;
    rollback_rfu_ = nullptr;
    rollback_emu_ = nullptr;
    rollback_run_ = nullptr;
}

bool OffersRollback()
{
    if (!rollback_enabled || !linkDriver)
        return false;
    return (linkDriver->mode == LINK_CABLE_SOCKET || linkDriver->mode == LINK_RFU_SOCKET
               || linkDriver->mode == LINK_GAMEBOY_SOCKET)
        && lanlink.numslaves > 0;
}

void RollbackFrame(GBA& gba, int ticks)
{
    g_linkGBA = &gba;
    if (RollbackRun(gba, ticks, [&gba](int t) { gba.GBAEmulateFrame(t); }))
        return;
    // A transfer in progress went with it, and would never end.
    if (gba.g_ioMem)
        WRITE16LE(&gba.g_ioMem[COMM_SIOCNT], (uint16_t)(READ16LE(&gba.g_ioMem[COMM_SIOCNT]) & ~0x80));
}

void RollbackFrame(GB& gb, int ticks)
{
    // (The Game Boy's transfer ends by itself.)
    RollbackRun(gb, ticks, [&gb](int t) { gb.gbEmulateFrame(t); });
}

// false: the session is over.
bool RollbackRun(Emulator& emu, int ticks, const LinkRollback::RunFrameFn& run_frame)
{
    rollback_emu_ = &emu;
    rollback_run_ = run_frame;
    if (rollback_->Frame(emu, ticks, run_frame)) {
        // The game stands still meanwhile: say why.
        if (rollback_->TakeHeldUp())
            systemScreenMessage(_("Waiting for the other player..."));
        return true;
    }
    // Over: the other player gone, the connection lost, or the two sides out
    // of step. It does not resume; it starts over, as the cable's session
    // does, and goes on trying until the link is closed.
    CableTrace("rollback: over: %s", rollback_->why());
    systemScreenMessage(rollback_->why());
    EndRollback();
    client_rollback = false;
    if (linkDriver && LinkModeReconnects(linkDriver->mode))
        BeginLinkReconnect();
    else
        CloseLink();
    return false;
}

void RollbackIdle(int ms)
{
    if (!rollback_ || !rollback_emu_) {
        if (ms > 0)
            sf::sleep(sf::milliseconds(ms));
        return;
    }
    rollback_->Idle(*rollback_emu_, ms, rollback_run_);
}

LinkRollbackFrameHook rollback_hook = nullptr;

void SetRollbackFrameHook(LinkRollbackFrameHook hook)
{
    rollback_hook = hook;
    if (rollback_)
        rollback_->set_frame_hook(hook);
}

bool RollbackStats(LinkRollbackStats* stats)
{
    if (!rollback_)
        return false;
    *stats = rollback_->stats();
    return true;
}

};

// Server
Link::CableServer::CableServer(void)
{
    intinbuffer = (int32_t*)inbuffer;
    uint16_tinbuffer = (uint16_t*)inbuffer;
    intoutbuffer = (int32_t*)outbuffer;
    uint16_toutbuffer = (uint16_t*)outbuffer;
    // Never let uninitialized stack/heap bytes reach the wire.
    memset(inbuffer, 0, sizeof(inbuffer));
    memset(outbuffer, 0, sizeof(outbuffer));
}

void Link::CableServer::Send(void)
{
    outbuffer[1] = L->tspeed;
    WRITE16LE(&uint16_toutbuffer[1], L->cable_data[0]);
    WRITE32LE(&intoutbuffer[1], L->transfer_start_time_from_master);

    for (bool& g : got)
        g = false;

    if (L->lanlink.numslaves == 1) {
        outbuffer[0] = 8;
        L->LinkSend(tcpsocket[1], outbuffer, 8);
    } else if (L->lanlink.numslaves == 2) {
        outbuffer[0] = 10;
        WRITE16LE(&uint16_toutbuffer[4], L->cable_data[2]);
        L->LinkSend(tcpsocket[1], outbuffer, 10);
        WRITE16LE(&uint16_toutbuffer[4], L->cable_data[1]);
        L->LinkSend(tcpsocket[2], outbuffer, 10);
    } else {
        outbuffer[0] = 12;
        WRITE16LE(&uint16_toutbuffer[4], L->cable_data[2]);
        WRITE16LE(&uint16_toutbuffer[5], L->cable_data[3]);
        L->LinkSend(tcpsocket[1], outbuffer, 12);
        WRITE16LE(&uint16_toutbuffer[4], L->cable_data[1]);
        L->LinkSend(tcpsocket[2], outbuffer, 12);
        WRITE16LE(&uint16_toutbuffer[5], L->cable_data[2]);
        L->LinkSend(tcpsocket[3], outbuffer, 12);
    }
}

// Receive data from all slaves to master. Returns true only when every
// slave's frame arrived intact this call; on a timeout the caller retries
// on its next update tick (the stream is still frame-aligned then).
bool Link::CableServer::Recv(void)
{
    sf::Clock budget;
    for (int i = 1; i <= L->lanlink.numslaves; i++) {
        if (got[i])
            continue;
        RecvResult r;
        for (;;) {
            int left = 50 - (int)budget.getElapsedTime().asMilliseconds();
            if (left < 0)
                left = 0;
            r = L->ReceiveCableFrame(tcpsocket[i], inbuffer, false, left, kLinkFrameRestMs);
            if (r == RecvResult::Ok && (uint8_t)inbuffer[1] == kLinkGpByte) {
                // A GP state frame racing the transfer start; cache it and
                // read this slave's actual data frame.
                L->gp_peer_rcnt[i] = READ16LE(&uint16_tinbuffer[1]);
                continue;
            }
            break;
        }
        // Not in yet (or the connection is being resumed): the caller
        // retries on its next update tick.
        if (r == RecvResult::Timeout || r == RecvResult::Suspended)
            return false;
        if (r == RecvResult::Dropped || (uint8_t)inbuffer[1] == kLinkGoodbyeByte) {
            char message[30];
            snprintf(message, sizeof(message), _("Player %d disconnected."), i + 1);
            systemScreenMessage(message);
            // Tell the remaining slaves and shut the session down. No
            // reply round-trip: a dead peer never answers, and the old
            // blocking wait for one could hang the emulator here.
            for (int j = 1; j <= L->lanlink.numslaves; j++) {
                if (j != i)
                    L->SendGoodbye(tcpsocket[j]);
                tcpsocket[j].socket().disconnect();
            }
            L->RequestLinkClose();
            return false;
        }
        L->cable_data[i] = READ16LE(&uint16_tinbuffer[1]);
        got[i] = true;
    }
    return true;
}

// Client
Link::CableClient::CableClient(void)
{
    intinbuffer = (int32_t*)inbuffer;
    uint16_tinbuffer = (uint16_t*)inbuffer;
    intoutbuffer = (int32_t*)outbuffer;
    uint16_toutbuffer = (uint16_t*)outbuffer;
    transferring = false;
    // Never let uninitialized stack/heap bytes reach the wire.
    memset(inbuffer, 0, sizeof(inbuffer));
    memset(outbuffer, 0, sizeof(outbuffer));
    return;
}

// Idle-time poll for the master starting a transfer (or leaving). It runs
// both from the frontend's per-frame CheckLinkConnection and from the
// tick-throttled idle poll in UpdateCableSocket, so it must cost
// microseconds when nothing is pending: a look, no wait, for the length
// byte. Windows' select() could report an idle socket ready, so a frame
// begun takes its budget from the caller: the per-frame probe asks for
// milliseconds, the transfer paths for the full amount.
void Link::CableClient::CheckConn(int budget_ms)
{
    RecvResult r = L->ReceiveCableFrame(L->lanlink.tcpsocket, inbuffer, true, 0,
        budget_ms < kLinkFrameRestMs ? budget_ms : kLinkFrameRestMs);
    if (r == RecvResult::Timeout || r == RecvResult::Suspended)
        return;
    if (r == RecvResult::Dropped || (uint8_t)inbuffer[1] == kLinkGoodbyeByte) {
        systemScreenMessage(_("Server disconnected."));
        L->RequestLinkClose();
        return;
    }
    if ((uint8_t)inbuffer[0] == 4 && (uint8_t)inbuffer[1] == kLinkGpByte) {
        // A GP state frame, not a transfer start; just cache it. Outside
        // GP mode it is the master's keepalive (see kSockKeepaliveTicks).
        L->gp_peer_rcnt[0] = READ16LE(&uint16_tinbuffer[1]);
        ++L->sock_master_gp_frames;
        if (L->sock_master_keepalives < INT_MAX)
            ++L->sock_master_keepalives;
        return;
    }
    const bool normal = (uint8_t)inbuffer[1] == kLinkNormalByte;
    if ((READ16LE(&L->LinkIoMem()[COMM_RCNT]) >> 14) == 2) {
        if (!normal)
            L->SendNotTakingPart(L->lanlink.tcpsocket);
        return;
    }
    transferring = true;
    L->sock_hold_released = false;
    L->sock_master_keepalives = 0;
    if (normal) {
        TakeNormal();
        return;
    }
    // The master's emulated time since its previous transfer completed
    // (CableServer::Send). This used to be zeroed here, so a 2-player
    // slave -- which only ever learns of a start through this poll -- had
    // nothing to pace its reply or its lead against.
    L->transfer_start_time_from_master = (int32_t)READ32LE(&intinbuffer[1]);
    L->cable_data[0] = READ16LE(&uint16_tinbuffer[1]);
    L->tspeed = inbuffer[1] & 3;
    L->CableTrace("sock[%d] CheckConn transfer detected data=%04x speed=%d",
        L->linkid, L->cable_data[0], L->tspeed);
    for (int i = 1, bytes = 4; i <= L->lanlink.numslaves; i++)
        if (i != L->linkid) {
            L->cable_data[i] = READ16LE(&uint16_tinbuffer[bytes]);
            bytes++;
        }
    return;
}

void Link::CableClient::TakeNormal()
{
    L->normal_pending = true;
    L->normal_mode = (uint8_t)inbuffer[2];
    L->transfer_start_time_from_master = (int32_t)READ32LE(&intinbuffer[1]);
    L->normal_word = READ32LE(&intinbuffer[2]);
    for (int i = 1, at = 6; i <= L->lanlink.numslaves; i++) {
        if (i != L->linkid)
            L->cable_data[i] = READ16LE(&uint16_tinbuffer[at++]);
    }
}

bool Link::CableClient::WaitData(int timeout_ms)
{
    // A whole frame in already (two came at once) needs no wait.
    LinkStream& sock = L->lanlink.tcpsocket;
    if (sock.Buffered() > 0 && sock.Buffered() >= sock.Data()[0])
        return true;
    return sock.Wait(timeout_ms);
}

// Receive the master's frame. Returns true only when a full frame arrived;
// on a timeout the caller retries next tick (the stream is frame-aligned),
// and `transferring` is deliberately left alone -- clearing it re-armed
// CheckConn, which then re-parsed this same frame with the clock field
// forced to zero.
bool Link::CableClient::Recv(void)
{
    // Master frames are 8/10/12 bytes for 1/2/3 slaves; goodbye is 4.
    RecvResult r = L->ReceiveCableFrame(L->lanlink.tcpsocket, inbuffer, true, 50, kLinkFrameRestMs);
    if (r == RecvResult::Timeout || r == RecvResult::Suspended)
        return false; // not in yet; retried next tick
    if (r == RecvResult::Dropped || (uint8_t)inbuffer[1] == kLinkGoodbyeByte) {
        systemScreenMessage(_("Server disconnected."));
        L->RequestLinkClose();
        return false;
    }
    if ((uint8_t)inbuffer[0] == 4 && (uint8_t)inbuffer[1] == kLinkGpByte) {
        // A GP state frame, not our transfer result; cache it and retry on
        // the next update tick (the stream is still frame-aligned).
        L->gp_peer_rcnt[0] = READ16LE(&uint16_tinbuffer[1]);
        return false;
    }
    if ((uint8_t)inbuffer[1] == kLinkNormalByte) {
        TakeNormal();
        return true;
    }
    L->tspeed = inbuffer[1] & 3;
    L->cable_data[0] = READ16LE(&uint16_tinbuffer[1]);
    L->transfer_start_time_from_master = (int32_t)READ32LE(&intinbuffer[1]);
    for (int i = 1, bytes = 4; i < L->lanlink.numslaves + 1; i++) {
        if (i != L->linkid) {
            L->cable_data[i] = READ16LE(&uint16_tinbuffer[bytes]);
            bytes++;
        }
    }
    return true;
}

void Link::CableClient::Send()
{
    outbuffer[0] = 4;
    outbuffer[1] = (char)(L->linkid << 2);
    WRITE16LE(&uint16_toutbuffer[1], L->cable_data[L->linkid]);
    L->LinkSend(L->lanlink.tcpsocket, outbuffer, 4);
    return;
}

// Server
Link::RFUServer::RFUServer(void)
{
}

sf::Packet& Link::RFUServer::Serialize(sf::Packet& packet, int slave)
{
    for (int i = 0; i < L->MaxClients(); i++) {
        if (i != slave) {
            // Every player with a room open, the server's own included: a
            // game looking for rooms is shown them all. (It was only the
            // last client that ever hosted: from then on no client saw a
            // room the server opened.)
            const bool open = L->rfu_data.rfu_broadcastdata[i][0] != 0;
            packet << open;
            packet << L->rfu_data.rfu_reqid[i];
            if (open) {
                for (int j = 0; j < 7; j++)
                    packet << L->rfu_data.rfu_broadcastdata[i][j];
            }
        }

        if (i == slave) {
            packet << L->rfu_data.rfu_clientidx[i];
            packet << L->rfu_data.rfu_is_host[i];
            packet << L->rfu_data.rfu_listback[i];

            if (L->rfu_data.rfu_listback[i] > 0)
                log("num_data_packets from %d to %d = %d\n", L->linkid, i, L->rfu_data.rfu_listback[i]);

            for (int j = 0; j <= L->rfu_data.rfu_listback[i]; j++) {
                packet << L->rfu_data.rfu_datalist[i][j & 0xff].len;

                for (int k = 0; k < L->rfu_data.rfu_datalist[i][j & 0xff].len; k++)
                    packet << L->rfu_data.rfu_datalist[i][j & 0xff].data[k];

                packet << L->rfu_data.rfu_datalist[i][j & 0xff].gbaid;
            }
        }
    }

    // Synchronise clocks by setting slave clock to master clock. Sent as
    // int32_t: int is not one of Packet's types where int32_t is long.
    packet << static_cast<int32_t>(L->linktime);
    return packet;
}

void Link::RFUServer::DeSerialize(sf::Packet& packet, int slave)
{
    bool slave_is_host = false;
    packet >> slave_is_host;
    packet >> L->rfu_data.rfu_reqid[slave];
    if (slave_is_host) {
        for (int j = 0; j < 7; j++)
            packet >> L->rfu_data.rfu_broadcastdata[slave][j];
    } else {
        L->rfu_data.rfu_broadcastdata[slave][0] = 0; // its room is closed
    }

    for (int i = 0; i < L->MaxClients(); i++) {
        if (i != slave) {
            packet >> L->rfu_data.rfu_clientidx[i];
            packet >> L->rfu_data.rfu_is_host[i];
            L->RFUTakeRecords(packet, i, slave);
        }
    }
}

void Link::RFUServer::Send(void)
{
    // One fresh packet per slave: Serialize() appends to the packet it is
    // given, so reusing one packet sent slave 2 a copy of slave 1's frame
    // followed by its own (and slave 3 all three).
    for (int i = 1; i <= L->lanlink.numslaves && i <= 3; i++) {
        sf::Packet packet;
        if (tcpsocket[i].SendPacket(Serialize(packet, i)))
            lead[i]++;
    }
}

// Receive data from all slaves to master
void Link::RFUServer::Recv(void)
{
    for (int i = 1; i <= L->lanlink.numslaves && i <= 3; i++) {
        // Every frame that has arrived (see RFUClient::Recv). A client runs
        // an exchange, and sends a frame, for each of the server's, so the
        // frames the server is owed say how far ahead it is. Nothing held
        // it back before: when it got the CPU and its client did not, it
        // ran seconds of the game ahead, the client's data reached its game
        // that late, and the game's RFU library gave the session up. Past
        // the lead it waits for the client, as long as a client waits for
        // it (RFUClient::Recv), which leaves room for an Internet link's
        // round trip of up to about 60 ms before the game slows.
        bool waited = false;
        sf::Clock wait_clock;
        for (;;) {
            sf::Packet packet;
            const LinkStream::Result r = tcpsocket[i].ReceivePacket(packet);
            // A goodbye is a packet with no data (see CloseSocket).
            if (r == LinkStream::Result::Dropped
                || (r == LinkStream::Result::Ok && packet.getDataSize() == 0)) {
                char message[30];
                snprintf(message, sizeof(message), _("Player %d disconnected."), i + 1);
                systemScreenMessage(message);
                L->RequestLinkClose();
                return;
            }
            // Only deserialize a fully-received packet. The old code ran
            // DeSerialize even on a partial/failed receive, writing
            // garbage over rfu_data for that slave.
            if (r == LinkStream::Result::Ok) {
                if (!L->RFUFrameValid(packet, i, false))
                    continue;
                DeSerialize(packet, i);
                if (lead[i] > 0)
                    lead[i]--;
                continue;
            }
            if (r == LinkStream::Result::Suspended || lead[i] <= RFU_SOCKET_MAX_LEAD || waited)
                break;
            const int left = 166 - (int)wait_clock.getElapsedTime().asMilliseconds();
            if (left <= 0 || !tcpsocket[i].Wait(left))
                waited = true; // a stalled client: the game goes on
        }
    }
}

// Client
Link::RFUClient::RFUClient(void)
{
    transferring = false;

}

sf::Packet& Link::RFUClient::Serialize(sf::Packet& packet)
{
    packet << L->rfu_ishost;
    packet << L->rfu_data.rfu_reqid[L->linkid];
    if (L->rfu_ishost) {
        for (int j = 0; j < 7; j++)
            packet << L->rfu_data.rfu_broadcastdata[L->linkid][j];
    }

    for (int i = 0; i < L->MaxClients(); i++) {
        if (i != L->linkid) {
            packet << L->rfu_data.rfu_clientidx[i];
            packet << L->rfu_data.rfu_is_host[i];
            packet << L->rfu_data.rfu_listback[i];

            if (L->rfu_data.rfu_listback[i] > 0)
                log("num_data_packets from %d to %d = %d\n", L->linkid, i, L->rfu_data.rfu_listback[i]);

            for (int j = 0; j <= L->rfu_data.rfu_listback[i]; j++) {
                packet << L->rfu_data.rfu_datalist[i][j].len;

                for (int k = 0; k < L->rfu_data.rfu_datalist[i][j].len; k++)
                    packet << L->rfu_data.rfu_datalist[i][j].data[k];

                packet << L->rfu_data.rfu_datalist[i][j].gbaid;
            }
        }
    }
    return packet;
}

void Link::RFUClient::DeSerialize(sf::Packet& packet)
{
    bool is_host = false;
    for (int i = 0; i < L->MaxClients(); i++) {
        if (i != L->linkid) {
            packet >> is_host;
            packet >> L->rfu_data.rfu_reqid[i];
            if (is_host) {
                for (int j = 0; j < 7; j++)
                    packet >> L->rfu_data.rfu_broadcastdata[i][j];
            } else {
                L->rfu_data.rfu_broadcastdata[i][0] = 0; // no room open
            }
        }

        if (i == L->linkid) {
            packet >> L->rfu_data.rfu_clientidx[i];
            packet >> L->rfu_data.rfu_is_host[i];
            L->RFUTakeRecords(packet, i, 0);
        }
    }

    // Synchronise clocks by setting slave clock to master clock
    int32_t master_linktime = 0;
    packet >> master_linktime;
    L->linktime = master_linktime;
}

void Link::RFUClient::Send()
{
    sf::Packet packet;
    (void)L->lanlink.tcpsocket.SendPacket(Serialize(packet));
}

// One exchange's worth of the server. The client runs an exchange per frame
// of the server's, and waits for one when it has none in hand, so the two
// games keep the same pace (the server waits in turn for a client that
// falls behind: RFUServer::Recv). The data of every frame that has arrived
// is taken in at once, though: taking one frame per exchange made a burst
// of them (a stall, an Internet link's jitter) a backlog that the data
// queued behind, reaching the game seconds late, and the game's RFU
// library gave the session up.
void Link::RFUClient::Recv(void)
{
    if (L->rfu_data.numgbas < 2)
        return;

    int frames = L->RFUClientTakeFrames(*this);
    if (frames < 0)
        return;
    unspent_frames += frames;
    if (unspent_frames == 0) {
        // Wait for a whole frame, not its first bytes: a frame split across
        // TCP segments wakes the wait with part of it, and returning then
        // ran the exchange without the server's data, as if none had come.
        sf::Clock budget;
        for (;;) {
            if (L->lanlink.tcpsocket.suspended())
                return; // held until the connection is resumed
            const int32_t left = 166 - budget.getElapsedTime().asMilliseconds();
            if (left <= 0 || !L->lanlink.tcpsocket.Wait(left)) {
                // No data within the window. Bail instead of falling
                // through to receive(): the old code deserialized an
                // unfilled packet, which wrote zeros over rfu_data and
                // corrupted the RFU state. Rate-limit the message; on a
                // slow link this fired every 166 ms.
                if (L->timeout_message_clock.getElapsedTime().asMilliseconds() > 3000) {
                    L->timeout_message_clock.restart();
                    systemScreenMessage(_("Server timed out."));
                }
                return;
            }
            frames = L->RFUClientTakeFrames(*this);
            if (frames < 0)
                return;
            if (frames > 0)
                break;
        }
        unspent_frames += frames;
    }
    unspent_frames--;
}

const Link::LinkDriver Link::linkDrivers[7] = {
    { LINK_CABLE_IPC, &Link::InitIPC, nullptr, &Link::StartCableIPC, &Link::UpdateCableIPC, &Link::CloseIPC, false },
    { LINK_RFU_IPC, &Link::InitIPC, nullptr, &Link::StartRFU, &Link::UpdateRFUIPC, &Link::CloseIPC, false },
    { LINK_GAMEBOY_IPC, &Link::InitIPC, nullptr, nullptr, nullptr, &Link::CloseIPC, false },
    { LINK_CABLE_SOCKET, &Link::InitSocket, &Link::ConnectUpdateSocket, &Link::StartCableSocket, &Link::UpdateCableSocket, &Link::CloseSocket, true },
    { LINK_RFU_SOCKET, &Link::InitSocket, &Link::ConnectUpdateRFUSocket, &Link::StartRFUSocket, &Link::UpdateRFUSocket, &Link::CloseSocket, true },
    { LINK_GAMECUBE_DOLPHIN, &Link::JoyBusConnect, nullptr, nullptr, &Link::JoyBusUpdate, &Link::JoyBusShutdown, false },
    { LINK_GAMEBOY_SOCKET, &Link::InitSocket, &Link::ConnectUpdateSocket, nullptr, nullptr, &Link::CloseSocket, true },
};

// C++14 has these defined outside the class too, where they are used.
constexpr int Link::trtimedata[4][4];
constexpr int Link::trtimeend[3][4];
constexpr int Link::kGpPeerPin[4];

// ---- The links ---------------------------------------------------------

namespace {

// The calling thread's link, when a LinkScope has given it one.
Link*& ThreadLink()
{
    VBAM_THREAD_LOCAL Link* link = nullptr;
    return link;
}

Link& ProcessLink()
{
    // Never deleted: the frontends' threads may still look at it on exit.
    static Link* const link = new Link();
    return *link;
}

Link& CurrentLink()
{
    Link* link = ThreadLink();
    return link ? *link : ProcessLink();
}

}  // namespace

Link* NewLink()
{
    return new Link();
}

Link* NewButtonsPlayerLink()
{
    Link* link = new Link();
    link->buttons_host = true;
    return link;
}

void DeleteLink(Link* link)
{
    if (!link)
        return;
    {
        LinkScope scope(link);
        link->CloseLink();
    }
    delete link;
}

LinkScope::LinkScope(Link* link)
    : previous_(ThreadLink())
{
    ThreadLink() = link;
}

LinkScope::~LinkScope()
{
    ThreadLink() = previous_;
}

const char* MakeInstanceFilename(const char* Input) { return CurrentLink().MakeInstanceFilename(Input); }
void SetLinkNamespace(const char* name) { CurrentLink().SetLinkNamespace(name); }
void SetLinkWaitHook(std::function<void()> hook) { CurrentLink().wait_hook = std::move(hook); }
const char* GetLinkNamespace() { return CurrentLink().GetLinkNamespace(); }
LinkMode GetLinkMode() { return CurrentLink().GetLinkMode(); }
bool IsLinkReconnecting() { return CurrentLink().IsLinkReconnecting(); }
bool IsLinkResuming() { return CurrentLink().IsLinkResuming(); }
LinkMode GetOpenLinkMode() { return CurrentLink().GetOpenLinkMode(); }
bool LinkHasOtherPlayer() { return CurrentLink().LinkHasOtherPlayer(); }
bool GetLinkServerHost(char* const host, size_t size) { return CurrentLink().GetLinkServerHost(host, size); }
bool SetLinkServerHost(const char* host) { return CurrentLink().SetLinkServerHost(host); }
void SetJoyBusPorts(uint16_t port, uint16_t clock_port)
{
    CurrentLink().joybus_port = port;
    CurrentLink().joybus_clock_port = clock_port;
}
int GetLinkPlayerId() { return CurrentLink().GetLinkPlayerId(); }
void SetLinkTimeout(int value) { CurrentLink().SetLinkTimeout(value); }
void EnableLinkServer(bool enable, int numSlaves) { CurrentLink().EnableLinkServer(enable, numSlaves); }
void EnableSpeedHacks(bool enable) { CurrentLink().EnableSpeedHacks(enable); }
void BootLink(int m_type, const char* host, bool m_hacks, int m_numplayers)
{
    CurrentLink().BootLink(m_type, host, m_hacks, m_numplayers);
}
ConnectionState InitLink(LinkMode mode, GB* gb, GBA* gba) { return CurrentLink().InitLink(mode, gb, gba); }
ConnectionState ConnectLinkUpdate(char* const message, size_t size) { return CurrentLink().ConnectLinkUpdate(message, size); }
bool LinkOwnsNormalSio(GBA& gba, uint16_t siocnt) { return CurrentLink().LinkOwnsNormalSio(gba, siocnt); }
bool LinkGroundsNormalInput() { return CurrentLink().LinkGroundsNormalInput(); }
void SetLinkObserver(LinkObserver observer) { CurrentLink().SetLinkObserver(observer); }
uint64_t GetLinkObserverClock() { return CurrentLink().GetLinkObserverClock(); }
void LinkObserveWrite(GBA& gba, uint16_t addr, uint16_t value) { CurrentLink().LinkObserveWrite(gba, addr, value); }
void StartLink(GBA& gba, uint16_t siocnt) { CurrentLink().StartLink(gba, siocnt); }
void StartGPLink(GBA& gba, uint16_t rcnt) { CurrentLink().StartGPLink(gba, rcnt); }
void LinkUpdate(GBA& gba, int ticks) { CurrentLink().LinkUpdate(gba, ticks); }
void SetLinkRollback(bool enable) { CurrentLink().rollback_enabled = enable; }
bool GetLinkRollback() { return CurrentLink().rollback_enabled; }
bool LinkRollbackActive() { return CurrentLink().rollback_ != nullptr; }
void LinkRollbackFrame(GBA& gba, int ticks) { CurrentLink().RollbackFrame(gba, ticks); }
void LinkRollbackFrame(GB& gb, int ticks) { CurrentLink().RollbackFrame(gb, ticks); }
bool gbLinkTimed()
{
    Link& link = CurrentLink();
    return link.rollback_ || link.GbAdapterActive();
}
void gbLinkTimedStart(uint8_t b, int half_cycles)
{
    if (LinkRollbackGB* gb = CurrentLink().rollback_gb_)
        gb->Start(b, half_cycles);
}
bool gbLinkTimedFinish(uint8_t* out)
{
    // The adapter's end clocks nothing back: the game keeps the 0xff of an
    // open cable.
    LinkRollbackGB* gb = CurrentLink().rollback_gb_;
    return !gb || gb->Finish(out);
}
bool gbLinkTimedTick(int half_cycles, bool listening, uint8_t b, uint8_t* out)
{
    Link& link = CurrentLink();
    if (link.rollback_gb_)
        return link.rollback_gb_->Tick(half_cycles, listening, b, out);
    if (link.rollback_gb4_)
        return link.rollback_gb4_->Tick(half_cycles, listening, b, out);
    return link.GbAdapterActive() && link.GbAdapterTick(half_cycles, listening, b, out);
}
void SetLinkGBAdapter(bool enable) { CurrentLink().gb_adapter_ = enable; }
void LinkRollbackIdle(int ms) { CurrentLink().RollbackIdle(ms); }
bool GetLinkRollbackStats(LinkRollbackStats* stats) { return CurrentLink().RollbackStats(stats); }
void SetLinkRollbackFrameHook(LinkRollbackFrameHook hook) { CurrentLink().SetRollbackFrameHook(hook); }
void CheckLinkConnection() { CurrentLink().CheckLinkConnection(); }
void CloseLink() { CurrentLink().CloseLink(); }
void GetLinkSocketNoDelay(int* sockets, int* nodelay) { CurrentLink().GetLinkSocketNoDelay(sockets, nodelay); }
void CleanLocalLink() { CurrentLink().CleanLocalLink(); }
GbLinkFlags& gbLinkFlags() { return CurrentLink().gb_flags; }
void gbInitLink() { CurrentLink().gbInitLink(); }
uint8_t gbStartLink(uint8_t b) { return CurrentLink().gbStartLink(b); }
uint16_t gbLinkUpdate(uint8_t b, int gbSerialOn) { return CurrentLink().gbLinkUpdate(b, gbSerialOn); }
void gbLinkTick(int half_cycles, bool listening) { CurrentLink().gbLinkTick(half_cycles, listening); }
bool gbLinkListenNow(uint8_t b, uint8_t* out) { return CurrentLink().gbLinkListenNow(b, out); }
void gbInitLinkIPC() { CurrentLink().gbInitLinkIPC(); }
uint8_t gbStartLinkIPC(uint8_t b) { return CurrentLink().gbStartLinkIPC(b); }
uint16_t gbLinkUpdateIPC(uint8_t b, int gbSerialOn) { return CurrentLink().gbLinkUpdateIPC(b, gbSerialOn); }
