// The network link's stream with its datagrams (LinkStream, LinkDatagrams):
// two streams over a loopback connection that a proxy delays, with the
// datagrams going straight. Whatever comes first, each end must read exactly
// the bytes the other sent, once and in order.

// The proxy's header first: it brings winsock2.h, which must come before the
// windows.h that SFML's headers bring (MinGW warns, and the build treats
// that as an error).
#include "link_latency_proxy.h"

#include "core/gba/internal/gbaLinkStream.h"

#include <gtest/gtest.h>

#include <chrono>
#include <random>
#include <string>
#include <thread>
#include <vector>

namespace {

const sf::IpAddress kLoopback(127, 0, 0, 1);
constexpr uint64_t kKey = 0x1234567890abcdefULL;

double Now()
{
    return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

// A server's stream (player 0) and a client's (player 1), connected through
// the proxy.
struct Pair {
    sf::TcpListener listener;
    LatencyProxy proxy;
    uint16_t proxy_port = 0;
    LinkStream server, client;
    LinkDatagrams server_datagrams, client_datagrams;
    std::string to_server, to_client;     // sent
    std::string at_server, at_client;     // read

    void Connect(sf::TcpSocket& from, sf::TcpSocket& to)
    {
        ASSERT_EQ(from.connect(kLoopback, proxy_port, sf::seconds(5)), sf::Socket::Status::Done);
        listener.setBlocking(true);
        ASSERT_EQ(listener.accept(to), sf::Socket::Status::Done);
    }

    void Start(unsigned delay_ms, bool datagrams = true)
    {
        ASSERT_EQ(listener.listen(0, kLoopback), sf::Socket::Status::Done);
        // A free port for the proxy: one the system just gave out.
        {
            sf::TcpListener probe;
            ASSERT_EQ(probe.listen(0, kLoopback), sf::Socket::Status::Done);
            proxy_port = probe.getLocalPort();
        }
        ASSERT_TRUE(proxy.Start(proxy_port, listener.getLocalPort(), delay_ms));
        Connect(client.socket(), server.socket());
        server.Begin(true);
        client.Begin(true);
        if (!datagrams)
            return;
        ASSERT_TRUE(server_datagrams.Open(0, kLoopback));
        client_datagrams.OpenUnbound();
        server.SetDatagrams(&server_datagrams, kKey, 0, 1);
        client.SetDatagrams(&client_datagrams, kKey, 1, 0, &kLoopback, server_datagrams.port());
    }

    static void Read(LinkStream& stream, std::string& into)
    {
        (void)stream.Pump();
        into.append((const char*)stream.Data(), stream.Buffered());
        stream.Consume(stream.Buffered());
    }

    void Pump()
    {
        Read(server, at_server);
        Read(client, at_client);
    }

    void SendToServer(const std::string& bytes)
    {
        to_server += bytes;
        ASSERT_TRUE(client.Send(bytes.data(), bytes.size()));
    }

    void SendToClient(const std::string& bytes)
    {
        to_client += bytes;
        ASSERT_TRUE(server.Send(bytes.data(), bytes.size()));
    }

    // Until both ends have everything sent, for at most `seconds`.
    bool Settle(double seconds)
    {
        const double until = Now() + seconds;
        while (Now() < until) {
            Pump();
            if (at_server.size() >= to_server.size() && at_client.size() >= to_client.size())
                return true;
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        return false;
    }
};

std::string Random(std::mt19937& rng, size_t size)
{
    std::string s(size, 0);
    for (char& c : s)
        c = (char)(rng() & 0xff);
    return s;
}

}  // namespace

// The datagrams bring the bytes before the delayed connection does, and
// what the connection brings later is not read a second time.
TEST(LinkStreamTest, DatagramsComeFirst)
{
    Pair p;
    p.Start(150);
    if (HasFatalFailure())
        return;
    double t0 = Now();
    p.SendToServer("hello, server");
    while (p.at_server.size() < p.to_server.size() && Now() < t0 + 5)
        p.Pump();
    EXPECT_LT(Now() - t0, 0.1);
    EXPECT_EQ(p.at_server, p.to_server);
    // The server answers to where the client's datagram came from.
    t0 = Now();
    p.SendToClient("hello, client");
    while (p.at_client.size() < p.to_client.size() && Now() < t0 + 5)
        p.Pump();
    EXPECT_LT(Now() - t0, 0.1);
    EXPECT_EQ(p.at_client, p.to_client);
    EXPECT_GT(p.server.datagram_bytes(), 0u);
    EXPECT_GT(p.client.datagram_bytes(), 0u);
    // The connection's copies arrive now.
    const double until = Now() + 0.5;
    while (Now() < until) {
        p.Pump();
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    EXPECT_EQ(p.at_server, p.to_server);
    EXPECT_EQ(p.at_client, p.to_client);
}

// Many sends both ways with every third datagram lost, some too long for a
// datagram: every byte once, in order.
TEST(LinkStreamTest, IntactWithLostDatagrams)
{
    Pair p;
    p.Start(20);
    if (HasFatalFailure())
        return;
    p.server_datagrams.set_test_loss(3);
    p.client_datagrams.set_test_loss(3);
    std::mt19937 rng(7);
    for (int i = 0; i < 3000; i++) {
        const size_t size = i % 500 == 499 ? 5000 : 1 + rng() % 60;
        if (rng() & 1)
            p.SendToServer(Random(rng, size));
        else
            p.SendToClient(Random(rng, size));
        p.Pump();
        if (i % 8 == 0)
            std::this_thread::sleep_for(std::chrono::microseconds(500));
    }
    EXPECT_TRUE(p.Settle(10));
    EXPECT_TRUE(p.at_server == p.to_server);
    EXPECT_TRUE(p.at_client == p.to_client);
    // The long sends come by the connection, and the datagrams after one
    // wait for it, but the stream is not left behind for good.
    EXPECT_GT(p.server.datagram_bytes(), p.server.rx_total() / 4);
    EXPECT_GT(p.client.datagram_bytes(), p.client.rx_total() / 4);
    fprintf(stderr, "by datagram first: %llu of %llu and %llu of %llu bytes\n",
        (unsigned long long)p.server.datagram_bytes(), (unsigned long long)p.server.rx_total(),
        (unsigned long long)p.client.datagram_bytes(), (unsigned long long)p.client.rx_total());
}

// A peer that has no datagrams: the connection carries everything.
TEST(LinkStreamTest, WithoutThePeersDatagrams)
{
    Pair p;
    p.Start(5, false);
    if (HasFatalFailure())
        return;
    // To a port nothing reads.
    sf::UdpSocket nobody;
    ASSERT_EQ(nobody.bind(0, kLoopback), sf::Socket::Status::Done);
    p.client_datagrams.OpenUnbound();
    p.client.SetDatagrams(&p.client_datagrams, kKey, 1, 0, &kLoopback, nobody.getLocalPort());
    std::mt19937 rng(9);
    for (int i = 0; i < 300; i++) {
        p.SendToServer(Random(rng, 1 + rng() % 40));
        p.SendToClient(Random(rng, 1 + rng() % 40));
        p.Pump();
    }
    EXPECT_TRUE(p.Settle(10));
    EXPECT_TRUE(p.at_server == p.to_server);
    EXPECT_TRUE(p.at_client == p.to_client);
    EXPECT_EQ(p.server.datagram_bytes(), 0u);
}

// A packet too long to be one of the link's is passed over, and the ones
// after it are read.
TEST(LinkStreamTest, SkipsAnOverlongPacket)
{
    Pair p;
    p.Start(1, false);
    if (HasFatalFailure())
        return;
    const uint32_t size = 3 * 1024 * 1024;
    std::string sent;
    for (int shift = 24; shift >= 0; shift -= 8)
        sent += (char)(size >> shift);
    sent.append(size, 'x');
    sent += std::string("\0\0\0\3abc", 7);
    size_t at = 0;
    std::string got;
    const double until = Now() + 20;
    while (got.empty() && Now() < until) {
        // Not far ahead of what has come: with a few megabytes on the way
        // Send() waits for the peer to read, which is this same thread.
        const size_t n = at - (size_t)p.server.rx_total() < 512 * 1024
            ? std::min<size_t>(16384, sent.size() - at) : 0;
        if (n) {
            ASSERT_TRUE(p.client.Send(sent.data() + at, n));
            at += n;
        }
        ASSERT_TRUE(p.client.Pump());
        sf::Packet packet;
        const LinkStream::Result r = p.server.ReceivePacket(packet);
        ASSERT_NE(r, LinkStream::Result::Dropped);
        if (r == LinkStream::Result::Ok)
            got.assign((const char*)packet.getData(), packet.getDataSize());
    }
    EXPECT_EQ(got, "abc");
}

// A connection lost and resumed, with bytes sent while it was gone: the new
// connection goes on from what each end has, however it came.
TEST(LinkStreamTest, ResumeWithDatagrams)
{
    Pair p;
    p.Start(30);
    if (HasFatalFailure())
        return;
    std::mt19937 rng(11);
    for (int i = 0; i < 200; i++) {
        p.SendToServer(Random(rng, 1 + rng() % 40));
        p.SendToClient(Random(rng, 1 + rng() % 40));
        p.Pump();
        if (i % 10 == 0)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    // The connection goes, before all it carried has arrived.
    p.client.socket().disconnect();
    const double until = Now() + 5;
    while (!(p.server.suspended() && p.client.suspended()) && Now() < until) {
        p.Pump();
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    ASSERT_TRUE(p.server.suspended());
    ASSERT_TRUE(p.client.suspended());
    for (int i = 0; i < 50; i++) {
        p.SendToServer(Random(rng, 1 + rng() % 40));
        p.SendToClient(Random(rng, 1 + rng() % 40));
    }
    p.Pump();
    sf::TcpSocket to_server, to_client;
    p.Connect(to_server, to_client);
    if (HasFatalFailure())
        return;
    const uint64_t server_has = p.server.rx_total(), client_has = p.client.rx_total();
    ASSERT_TRUE(p.server.Resume(std::move(to_client), client_has));
    ASSERT_TRUE(p.client.Resume(std::move(to_server), server_has));
    for (int i = 0; i < 200; i++) {
        p.SendToServer(Random(rng, 1 + rng() % 40));
        p.SendToClient(Random(rng, 1 + rng() % 40));
        p.Pump();
        if (i % 10 == 0)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    EXPECT_TRUE(p.Settle(10));
    EXPECT_TRUE(p.at_server == p.to_server);
    EXPECT_TRUE(p.at_client == p.to_client);
}
