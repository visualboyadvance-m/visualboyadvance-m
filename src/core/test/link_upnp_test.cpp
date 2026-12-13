// Tests for the link's UPnP module (core/gba/linkUpnp.h) that need no
// router: the address classification, the decision whether a server gets
// mapped, and that nothing starts for a loopback server, with the option
// off, without UPnP compiled in or after Shutdown(). Nothing here sends a
// packet: every case that could start discovery is one the module refuses.

#include "core/gba/linkUpnp.h"

#include <gtest/gtest.h>

#include <string>

using link_upnp::AddressKind;
using link_upnp::ClassifyIPv4;

TEST(LinkUpnpAddress, ClassifiesPrivateRanges) {
    EXPECT_EQ(ClassifyIPv4("10.0.0.1"), AddressKind::kPrivate);
    EXPECT_EQ(ClassifyIPv4("10.255.255.255"), AddressKind::kPrivate);
    EXPECT_EQ(ClassifyIPv4("172.16.0.1"), AddressKind::kPrivate);
    EXPECT_EQ(ClassifyIPv4("172.31.255.254"), AddressKind::kPrivate);
    EXPECT_EQ(ClassifyIPv4("192.168.1.1"), AddressKind::kPrivate);

    // Just outside 172.16/12.
    EXPECT_EQ(ClassifyIPv4("172.15.255.255"), AddressKind::kPublic);
    EXPECT_EQ(ClassifyIPv4("172.32.0.0"), AddressKind::kPublic);
}

TEST(LinkUpnpAddress, ClassifiesCarrierGradeNat) {
    EXPECT_EQ(ClassifyIPv4("100.64.0.1"), AddressKind::kSharedCgn);
    EXPECT_EQ(ClassifyIPv4("100.127.255.255"), AddressKind::kSharedCgn);
    EXPECT_EQ(ClassifyIPv4("100.63.255.255"), AddressKind::kPublic);
    EXPECT_EQ(ClassifyIPv4("100.128.0.0"), AddressKind::kPublic);
}

TEST(LinkUpnpAddress, ClassifiesSpecialBlocks) {
    EXPECT_EQ(ClassifyIPv4("127.0.0.1"), AddressKind::kLoopback);
    EXPECT_EQ(ClassifyIPv4("127.1.2.3"), AddressKind::kLoopback);
    EXPECT_EQ(ClassifyIPv4("169.254.10.20"), AddressKind::kLinkLocal);
    EXPECT_EQ(ClassifyIPv4("0.0.0.0"), AddressKind::kReserved);
    EXPECT_EQ(ClassifyIPv4("192.0.2.1"), AddressKind::kReserved);
    EXPECT_EQ(ClassifyIPv4("198.51.100.7"), AddressKind::kReserved);
    EXPECT_EQ(ClassifyIPv4("203.0.113.1"), AddressKind::kReserved);
    EXPECT_EQ(ClassifyIPv4("198.18.0.1"), AddressKind::kReserved);
    EXPECT_EQ(ClassifyIPv4("224.0.0.251"), AddressKind::kReserved);
    EXPECT_EQ(ClassifyIPv4("255.255.255.255"), AddressKind::kReserved);
}

TEST(LinkUpnpAddress, ClassifiesPublic) {
    EXPECT_EQ(ClassifyIPv4("8.8.8.8"), AddressKind::kPublic);
    EXPECT_EQ(ClassifyIPv4("1.1.1.1"), AddressKind::kPublic);
    EXPECT_EQ(ClassifyIPv4("93.184.216.34"), AddressKind::kPublic);
    EXPECT_TRUE(link_upnp::IsPublic(ClassifyIPv4("8.8.4.4")));
    EXPECT_FALSE(link_upnp::IsPublic(ClassifyIPv4("100.64.0.1")));
    EXPECT_FALSE(link_upnp::IsPublic(ClassifyIPv4("192.168.0.1")));
}

TEST(LinkUpnpAddress, RejectsMalformed) {
    for (const char* bad : {"", "*", "localhost", "1.2.3", "1.2.3.4.5", "256.1.1.1",
                            "1.2.3.4 ", " 1.2.3.4", "1..2.3", "1.2.3.", "a.b.c.d",
                            "1234.1.1.1", "::1", "-1.2.3.4"}) {
        EXPECT_EQ(ClassifyIPv4(bad), AddressKind::kInvalid) << '"' << bad << '"';
    }
}

TEST(LinkUpnpLoopback, RecognizesLoopbackHosts) {
    EXPECT_TRUE(link_upnp::IsLoopbackHost("127.0.0.1"));
    EXPECT_TRUE(link_upnp::IsLoopbackHost("127.0.1.1"));
    EXPECT_TRUE(link_upnp::IsLoopbackHost("localhost"));
    EXPECT_TRUE(link_upnp::IsLoopbackHost("LocalHost"));
    EXPECT_TRUE(link_upnp::IsLoopbackHost("::1"));

    EXPECT_FALSE(link_upnp::IsLoopbackHost("*"));
    EXPECT_FALSE(link_upnp::IsLoopbackHost("0.0.0.0"));
    EXPECT_FALSE(link_upnp::IsLoopbackHost("192.168.1.2"));
    EXPECT_FALSE(link_upnp::IsLoopbackHost("example.com"));
}

TEST(LinkUpnpDecision, NeverMapsLoopbackOrWhenDisabled) {
    EXPECT_FALSE(link_upnp::ShouldMapPort(true, "127.0.0.1"));
    EXPECT_FALSE(link_upnp::ShouldMapPort(true, "localhost"));
    EXPECT_FALSE(link_upnp::ShouldMapPort(false, "*"));
    EXPECT_FALSE(link_upnp::ShouldMapPort(false, "192.168.1.2"));

    // Every interface, or one LAN address: mapped where UPnP is built in.
    EXPECT_EQ(link_upnp::ShouldMapPort(true, "*"), link_upnp::Compiled());
    EXPECT_EQ(link_upnp::ShouldMapPort(true, "192.168.1.2"), link_upnp::Compiled());

#if defined(VBAM_ENABLE_UPNP)
    EXPECT_TRUE(link_upnp::Compiled());
#else
    EXPECT_FALSE(link_upnp::Compiled());
#endif
}

// The cases below set the module state they need, so they pass alone (ctest
// runs each in its own process) or in order in one run, Shutdown() last.

TEST(LinkUpnpModule, LoopbackServerStartsNothing) {
    link_upnp::SetEnabled(true);
    EXPECT_FALSE(link_upnp::OnServerListening(20000, "127.0.0.1"));
    EXPECT_FALSE(link_upnp::OnServerListening(20000, "localhost"));
    EXPECT_EQ(link_upnp::ActiveSessions(), 0);
    link_upnp::OnServerClosed();
    link_upnp::DeliverMessages();
}

TEST(LinkUpnpModule, DisabledServerStartsNothing) {
    link_upnp::SetEnabled(false);
    EXPECT_FALSE(link_upnp::Enabled());
    EXPECT_FALSE(link_upnp::OnServerListening(20000, "*"));
    EXPECT_EQ(link_upnp::ActiveSessions(), 0);
    link_upnp::OnServerClosed();
}

TEST(LinkUpnpModule, DisabledQueryAnswersEmptyAtOnce) {
    link_upnp::SetEnabled(false);
    bool called = false;
    std::string result = "unset";
    link_upnp::QueryExternalAddressAsync([&](const std::string& address) {
        called = true;
        result = address;
    });
    // With the option off (or no UPnP built in) there is no worker: the
    // answer comes before the call returns.
    EXPECT_TRUE(called);
    EXPECT_EQ(result, "");
}

TEST(LinkUpnpModule, NothingStartsAfterShutdown) {
    link_upnp::Shutdown(0);
    link_upnp::SetEnabled(true);
    EXPECT_FALSE(link_upnp::OnServerListening(20000, "*"));
    EXPECT_EQ(link_upnp::ActiveSessions(), 0);

    bool called = false;
    link_upnp::QueryExternalAddressAsync([&](const std::string&) { called = true; });
#if defined(VBAM_ENABLE_UPNP)
    EXPECT_FALSE(called);
#else
    EXPECT_TRUE(called);
#endif
}
