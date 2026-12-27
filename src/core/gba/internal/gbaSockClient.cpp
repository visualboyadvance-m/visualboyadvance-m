// winsock2.h must come before anything that may pull in windows.h, which the
// SFML network headers do (via ghc filesystem.hpp), or the mingw headers warn.
#if defined(_WIN32)
#include <winsock2.h>
#endif

#include "core/gba/internal/gbaSockClient.h"

#include <algorithm>

#if defined(NO_LINK)
#error "This file should not be compiled with NO_LINK."
#endif  // defined(NO_LINK)

#if !defined(_WIN32)
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/socket.h>
#endif

// Currently only for Joybus communications

// A second, in the GBA's cycles: more than that behind Dolphin it does not try
// to catch up.
static const int32_t kMaxClock = 16777216;

// The JoyBus protocol is a per-command request/response of a few bytes;
// Nagle + delayed ACK would serialize it at ACK latency (worst on Windows,
// ~200 ms), so disable it like the LAN link sockets do (see gbaLink.cpp).
static void SockSetNoDelay(sf::TcpSocket& sock)
{
    const int one = 1;
    setsockopt(sock.getNativeHandle(), IPPROTO_TCP, TCP_NODELAY,
        (const char*)&one, sizeof(one));
}

GBASockClient::GBASockClient(sf::IpAddress server_addr, uint16_t port, uint16_t clock_port)
{
    // Not blocking from the start: a computer that is off or not reachable
    // would hold up the emulator for minutes.
    client.setBlocking(false);
    clock_client.setBlocking(false);

    (void)client.connect(server_addr, port);
    SockSetNoDelay(client);
    (void)clock_client.connect(server_addr, clock_port);
    SockSetNoDelay(clock_client);
}

GBASockClient::~GBASockClient()
{
    client.disconnect();
    clock_client.disconnect();
}

bool GBASockClient::IsConnected()
{
    if (!is_connected && !is_disconnected)
        is_connected = client.getRemotePort() != 0 && clock_client.getRemotePort() != 0;
    return is_connected && !is_disconnected;
}

bool GBASockClient::IsTimedOut() const
{
    return !is_connected && since_start.getElapsedTime() > sf::seconds(3);
}

void GBASockClient::Send(const std::vector<uint8_t>& data)
{
    (void)client.send(data.data(), data.size());
}

// TCP may give a part of what was sent, or more than one: `have` of the bytes
// in the buffer are here, and it takes no more than are wanted.
bool GBASockClient::Receive(sf::TcpSocket& socket, uint8_t* buffer, int& have, int want)
{
    while (have < want) {
        std::size_t received = 0;
        const sf::Socket::Status status = socket.receive(buffer + have, want - have, received);
        have += (int)received;
        if (status == sf::Socket::Status::Disconnected || status == sf::Socket::Status::Error)
            Disconnect();
        if (received == 0)
            break;
    }
    return have >= want;
}

bool GBASockClient::ReceiveCommand(uint8_t (&command)[kCommandSize])
{
    constexpr uint8_t kWrite = 0x15;
    bool got = false;

    while (!is_disconnected && Receive(client, command_in, command_size, 1)) {
        const int size = command_in[0] == kWrite ? (int)kCommandSize : 1;
        // Another has begun: nobody waits for the answer to the last.
        got = false;
        if (!Receive(client, command_in, command_size, size))
            break;
        std::copy(command_in, command_in + kCommandSize, command);
        command_size = 0;
        got = true;
    }
    return got && !is_disconnected;
}

bool GBASockClient::WaitForCommand(int milliseconds)
{
    sf::SocketSelector selector;
    selector.add(client);
    return selector.wait(sf::milliseconds(milliseconds));
}

void GBASockClient::ReceiveClock()
{
    while (!is_disconnected && Receive(clock_client, clock_in, clock_size, 4)) {
        clock_size = 0;
        const uint32_t ticks = ((uint32_t)clock_in[0] << 24) | ((uint32_t)clock_in[1] << 16)
            | ((uint32_t)clock_in[2] << 8) | clock_in[3];
        AddClock((int32_t)(std::min<uint32_t>)(ticks, kMaxClock));
    }
}

void GBASockClient::AddClock(int32_t ticks)
{
    clock = (std::min)(clock + ticks, kMaxClock);
}

void GBASockClient::SpendClock(uint32_t ticks)
{
    clock = (uint32_t)clock > ticks ? clock - (int32_t)ticks : 0;
}

void GBASockClient::Disconnect()
{
    is_disconnected = true;
    client.disconnect();
    clock_client.disconnect();
}
