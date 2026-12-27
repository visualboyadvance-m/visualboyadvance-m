#ifndef VBAM_CORE_GBA_INTERNAL_GBASOCKCLIENT_H_
#define VBAM_CORE_GBA_INTERNAL_GBASOCKCLIENT_H_

#if defined(NO_LINK)
#error "This file should not be included with NO_LINK."
#endif  // defined(NO_LINK)

#include <cstdint>
#include <vector>

#include "../../../../third_party/sfml/include/SFML/Network.hpp"

// A GBA's connection to Dolphin, for the JOY bus. Nothing here waits for
// Dolphin except WaitForCommand().
class GBASockClient {
public:
    // Where Dolphin listens for a GBA, and for the one that gets its clock.
    static constexpr uint16_t kPort = 0xd6ba;
    static constexpr uint16_t kClockPort = 0xc10c;

    // The longest command: WRITE and its word.
    static constexpr int kCommandSize = 5;

    // Starts to connect.
    GBASockClient(sf::IpAddress server_addr, uint16_t port, uint16_t clock_port);
    ~GBASockClient();

    // Whether both connections are up.
    bool IsConnected();
    // Whether they are not, a while after they were started.
    bool IsTimedOut() const;
    bool IsDisconnected() const { return is_disconnected; }

    // Takes a whole command, if one is here. Of more than one it is the last:
    // Dolphin sends another only when it has given up on the one before.
    bool ReceiveCommand(uint8_t (&command)[kCommandSize]);
    bool WaitForCommand(int milliseconds);
    void Send(const std::vector<uint8_t>& data);

    // The time that Dolphin has told the GBA to run for, in its cycles.
    void ReceiveClock();
    void AddClock(int32_t ticks);
    void SpendClock(uint32_t ticks);
    bool HasClock() const { return clock > 0; }

private:
    bool Receive(sf::TcpSocket& socket, uint8_t* buffer, int& have, int want);
    void Disconnect();

    sf::TcpSocket client;
    sf::TcpSocket clock_client;
    sf::Clock since_start;

    uint8_t command_in[kCommandSize] = {};
    int command_size = 0;
    uint8_t clock_in[4] = {};
    int clock_size = 0;

    int32_t clock = 0;
    bool is_connected = false;
    bool is_disconnected = false;
};

#endif  // VBAM_CORE_GBA_INTERNAL_GBASOCKCLIENT_H_
