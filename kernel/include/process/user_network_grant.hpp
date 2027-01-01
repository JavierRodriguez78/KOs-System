#pragma once
#include <process/user_process.hpp>
#include <kos/user_tcp_test.h>

namespace kos::process {

    enum class UserTcpProfile : uint8_t { Disabled, OutgoingFixture, PassiveFixture, LocalPair, LocalApplication, PrivateServerApplication, PrivateClientApplication, PrivateCombinedApplication, PortcheckApplication };

    struct UserNetworkGrant {
        uint32_t owner = 0;
        uint32_t uid = 0xffffffffu;
        uint8_t peer = 0xff;
        uint32_t servers[3] = {0, 0, 0};   // TcpIpinfo: the RDAP servers and the target its launcher chose
    };

    // A verified, live ipinfo grant may use only the three addresses chosen
    // by its launcher, and only TLS port 443. The mailbox separately checks
    // that the selected address is reachable via the authorized public route.
    constexpr bool AllowsIpinfoEndpoint(const UserNetworkGrant& grant, uint32_t address, uint32_t port) {
        return grant.owner && grant.peer == UserProcessContext::TcpIpinfo && address && port == 443 &&
               (address == grant.servers[0] || address == grant.servers[1] || address == grant.servers[2]);
    }

    // The syscall table chooses which operations exist in the image. This
    // policy separately authorizes a live process, never an address or port.
    constexpr bool AllowsUserNetworkOp(uint32_t op, bool dns, UserTcpProfile profile, uint8_t peer) {
        if (profile == UserTcpProfile::PortcheckApplication) {
            // ipinfo's RDAP (#444): a client that writes, to its launcher's servers only
            if (peer == UserProcessContext::TcpIpinfo)
                return op == KOS_SC_TCP_CONNECT_IPV4 || op == KOS_SC_TCP_POLL || op == KOS_SC_TCP_READ ||
                    op == KOS_SC_TCP_WRITE || op == KOS_SC_TCP_CANCEL || op == KOS_SC_TCP_CLOSE;
            // KOs Browser (#171): its own DNS, and a client to public web
            // servers (ports 80 and 443, OpenMailboxBrowser)
            if (peer == UserProcessContext::TcpBrowser)
                return op == KOS_SC_DNS_START || op == KOS_SC_DNS_TAKE || op == KOS_SC_DNS_CLOSE ||
                    op == KOS_SC_TCP_CONNECT_IPV4 || op == KOS_SC_TCP_POLL || op == KOS_SC_TCP_READ ||
                    op == KOS_SC_TCP_WRITE || op == KOS_SC_TCP_CANCEL || op == KOS_SC_TCP_CLOSE;
            // The web server (#615): listen, accept and its streams, plus a
            // loopback connect to its own listener (OpenServerConnect); the
            // kernel checks the address, port and user of each listen
            if (peer == UserProcessContext::TcpWebServer)
                return op == KOS_SC_TCP_LISTEN_IPV4 || op == KOS_SC_TCP_ACCEPT ||
                    op == KOS_SC_TCP_CONNECT_IPV4 || op == KOS_SC_TCP_POLL || op == KOS_SC_TCP_READ ||
                    op == KOS_SC_TCP_WRITE || op == KOS_SC_TCP_CANCEL || op == KOS_SC_TCP_CLOSE;
            if (peer != UserProcessContext::TcpPortcheck) return false;
            return op == KOS_SC_TCP_CONNECT_IPV4 || op == KOS_SC_TCP_POLL ||
                op == KOS_SC_TCP_READ || op == KOS_SC_TCP_CANCEL || op == KOS_SC_TCP_CLOSE;
        }
        if (profile == UserTcpProfile::LocalApplication || profile == UserTcpProfile::PrivateServerApplication ||
            profile == UserTcpProfile::PrivateClientApplication || profile == UserTcpProfile::PrivateCombinedApplication) {
            const bool server = profile == UserTcpProfile::LocalApplication
                ? peer == UserProcessContext::TcpLocalServer :
                profile == UserTcpProfile::PrivateServerApplication && peer == UserProcessContext::TcpPrivateServer;
            const bool client = (profile == UserTcpProfile::LocalApplication && peer == UserProcessContext::TcpLocalClient) ||
                ((profile == UserTcpProfile::PrivateClientApplication || profile == UserTcpProfile::PrivateCombinedApplication) &&
                 peer == UserProcessContext::TcpPrivateClient);
            switch (op) {
            case KOS_SC_DNS_START: case KOS_SC_DNS_TAKE: case KOS_SC_DNS_CLOSE:
                return profile == UserTcpProfile::PrivateCombinedApplication && dns;
            case KOS_SC_TCP_CONNECT_IPV4: return client;
            case KOS_SC_TCP_LISTEN_IPV4: case KOS_SC_TCP_ACCEPT: return server;
            case KOS_SC_TCP_READ: case KOS_SC_TCP_WRITE: case KOS_SC_TCP_POLL:
            case KOS_SC_TCP_CLOSE: case KOS_SC_TCP_CANCEL: return server || client;
            default: return false; // no legacy test selectors in application images
            }
        }
        switch (op) {
        case KOS_SC_DNS_START: case KOS_SC_DNS_POLL: case KOS_SC_DNS_CLOSE: case KOS_SC_DNS_TAKE:
            return dns;
        case KOS_SC_TCP_CONNECT_IPV4:
            return profile == UserTcpProfile::LocalPair && peer == UserProcessContext::TcpFixtureLocalClient;
        case KOS_SC_TCP_READ: case KOS_SC_TCP_WRITE: case KOS_SC_TCP_POLL:
        case KOS_SC_TCP_CLOSE: case KOS_SC_TCP_CANCEL:
            return (profile == UserTcpProfile::LocalPair && peer == UserProcessContext::TcpFixtureLocalClient) ||
                ((profile == UserTcpProfile::PassiveFixture || profile == UserTcpProfile::LocalPair) &&
                    peer == UserProcessContext::TcpFixtureListener);
        case KOS_SC_TCP_LISTEN_IPV4: case KOS_SC_TCP_ACCEPT:
        case KOS_SC_TEST_TCP_LISTEN: case KOS_SC_TEST_TCP_ACCEPT:
            return (profile == UserTcpProfile::PassiveFixture || profile == UserTcpProfile::LocalPair) &&
                peer == UserProcessContext::TcpFixtureListener;
        case KOS_SC_TEST_TCP_OPEN:
            return profile == UserTcpProfile::OutgoingFixture && peer <= 2;
        case KOS_SC_TEST_TCP_READ: case KOS_SC_TEST_TCP_WRITE: case KOS_SC_TEST_TCP_POLL:
        case KOS_SC_TEST_TCP_CLOSE: case KOS_SC_TEST_TCP_CANCEL:
            return (profile == UserTcpProfile::OutgoingFixture && peer <= 2) ||
                ((profile == UserTcpProfile::PassiveFixture || profile == UserTcpProfile::LocalPair) &&
                    peer == UserProcessContext::TcpFixtureListener);
        default:
            return false;
        }
    }

    constexpr UserNetworkGrant AuthorizeUserNetworkOp(uint32_t op, uint32_t task_id, uint32_t uid,
                                                      bool live, bool dns, UserTcpProfile profile,
                                                      uint8_t peer) {
        if (!live || !task_id || (task_id & kIsolatedPidBit) || uid == 0xffffffffu ||
            ((profile == UserTcpProfile::LocalApplication || profile == UserTcpProfile::PrivateServerApplication ||
            profile == UserTcpProfile::PrivateClientApplication || profile == UserTcpProfile::PrivateCombinedApplication ||
            (profile == UserTcpProfile::PortcheckApplication && peer != UserProcessContext::TcpIpinfo &&
             peer != UserProcessContext::TcpBrowser && peer != UserProcessContext::TcpWebServer)) && uid != 0) ||
            !AllowsUserNetworkOp(op, dns, profile, peer)) return {};
        return {task_id | kIsolatedPidBit, uid, peer};
    }
}
