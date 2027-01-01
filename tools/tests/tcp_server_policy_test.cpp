// Host test of the web server's listening policy (#615): who may listen
// where, which peers and packets a listener sees, the role's operations and
// its own mailbox (kernel/include/net/tcp_server_policy.hpp,
// process/user_network_grant.hpp, net/user_tcp_mailbox.hpp).
#include <net/tcp_server_policy.hpp>
#include <net/user_tcp_mailbox.hpp>
#include <process/user_network_grant.hpp>
#include <cstdio>
#include <initializer_list>

using namespace kos::net;
using namespace kos::net::tcp_server;
using kos::process::UserProcessContext;
using kos::process::UserTcpProfile;

static int failures;
#define CHECK(x) do { if (!(x)) { ++failures; std::printf("FAIL line %d: %s\n", __LINE__, #x); } } while (0)

constexpr uint32_t Link = 0x0a00020fu, Mask = 0xffffff00u;   // 10.0.2.15/24
constexpr uint32_t Root = 0, User = 1000;

static int32_t listen(uint32_t address, uint32_t port, uint32_t uid, uint32_t link = Link) {
    Scope scope{};
    return AuthorizeListen(address, port, uid, link, scope);
}

static void test_listen() {
    Scope scope{};
    // Loopback: any user with the role, unprivileged ports
    CHECK(AuthorizeListen(LoopbackAddress, 8080, User, Link, scope) == KOS_SC_OK && scope == Scope::Loopback);
    CHECK(listen(LoopbackAddress, 65535, User) == KOS_SC_OK);
    CHECK(listen(LoopbackAddress, 1024, User) == KOS_SC_OK);
    // Loopback works without a network address too
    CHECK(listen(LoopbackAddress, 8080, User, 0) == KOS_SC_OK);
    // LAN and every interface: root only
    CHECK(AuthorizeListen(Link, 8080, Root, Link, scope) == KOS_SC_OK && scope == Scope::Lan);
    CHECK(AuthorizeListen(AnyAddress, 8080, Root, Link, scope) == KOS_SC_OK && scope == Scope::All);
    CHECK(listen(Link, 8080, User) == KOS_SC_E_ACCESS);
    CHECK(listen(AnyAddress, 8080, User) == KOS_SC_E_ACCESS);
    // Only our own address: not another host, not another loopback address
    CHECK(listen(0x0a000210u, 8080, Root) == KOS_SC_E_ACCESS);
    CHECK(listen(0x08080808u, 8080, Root) == KOS_SC_E_ACCESS);
    CHECK(listen(0x7f000002u, 8080, Root) == KOS_SC_E_ACCESS);
    CHECK(listen(0x0a00020fu, 8080, Root, 0) == KOS_SC_E_UNAVAILABLE);   // no address yet
    CHECK(listen(AnyAddress, 8080, Root, 0) == KOS_SC_OK);               // loopback part
    // Ports below 1024: 80 and 443, root only
    CHECK(listen(LoopbackAddress, 80, Root) == KOS_SC_OK);
    CHECK(listen(Link, 443, Root) == KOS_SC_OK);
    CHECK(listen(LoopbackAddress, 80, User) == KOS_SC_E_ACCESS);
    CHECK(listen(LoopbackAddress, 443, User) == KOS_SC_E_ACCESS);
    CHECK(listen(LoopbackAddress, 22, Root) == KOS_SC_E_ACCESS);
    CHECK(listen(LoopbackAddress, 1023, Root) == KOS_SC_E_ACCESS);
    // Malformed
    CHECK(listen(LoopbackAddress, 0, Root) == KOS_SC_E_ARGUMENT);
    CHECK(listen(LoopbackAddress, 65536, Root) == KOS_SC_E_ARGUMENT);
    CHECK(listen(LoopbackAddress, 8080, 0xffffffffu) == KOS_SC_E_ACCESS);  // no user
    CHECK(PortAllowed(8080, User) && !PortAllowed(0, Root) && !PortAllowed(70000, Root));
}

static void test_peers_and_connect() {
    // A loopback listener sees loopback peers only
    CHECK(PeerAllowed(Scope::Loopback, 0x7f000001u, Link, Mask));
    CHECK(!PeerAllowed(Scope::Loopback, 0x0a000202u, Link, Mask));
    // A LAN listener: subnet hosts and the gateway, not loopback or the Internet
    CHECK(PeerAllowed(Scope::Lan, 0x0a000202u, Link, Mask));
    CHECK(PeerAllowed(Scope::Lan, 0x0a000264u, Link, Mask));
    CHECK(!PeerAllowed(Scope::Lan, 0x7f000001u, Link, Mask));
    CHECK(!PeerAllowed(Scope::Lan, 0x08080808u, Link, Mask));
    CHECK(!PeerAllowed(Scope::Lan, 0x0a000300u + 5, Link, Mask));          // another subnet
    CHECK(!PeerAllowed(Scope::Lan, 0x0a0002ffu, Link, Mask));              // broadcast
    CHECK(!PeerAllowed(Scope::Lan, 0x0a000200u, Link, Mask));              // network address
    CHECK(!PeerAllowed(Scope::Lan, Link, Link, Mask));                     // ourselves from outside
    CHECK(!PeerAllowed(Scope::Lan, 0x0a000202u, 0, Mask));                 // no address
    // Every interface: both
    CHECK(PeerAllowed(Scope::All, 0x7f000001u, Link, Mask));
    CHECK(PeerAllowed(Scope::All, 0x0a000202u, Link, Mask));
    CHECK(!PeerAllowed(Scope::All, 0x08080808u, Link, Mask));
    // The role's own health check: 127.0.0.1 and the live listener's port
    CHECK(ConnectAllowed(LoopbackAddress, 8080, true, Scope::Loopback, 8080));
    CHECK(ConnectAllowed(LoopbackAddress, 8080, true, Scope::All, 8080));
    CHECK(!ConnectAllowed(LoopbackAddress, 8080, false, Scope::Loopback, 8080));
    CHECK(!ConnectAllowed(LoopbackAddress, 8081, true, Scope::Loopback, 8080));
    CHECK(!ConnectAllowed(LoopbackAddress, 8080, true, Scope::Lan, 8080));
    CHECK(!ConnectAllowed(Link, 8080, true, Scope::All, 8080));
    CHECK(!ConnectAllowed(0x0a000202u, 8080, true, Scope::All, 8080));
}

// A 40-byte IPv4/TCP segment
struct Segment { uint8_t b[40]{}; };
static Segment segment(uint32_t src, uint32_t dst, uint16_t sport, uint16_t dport, uint8_t flags) {
    Segment s;
    s.b[0] = 0x45; s.b[3] = 40; s.b[8] = 64; s.b[9] = 6;
    for (int i = 0; i < 4; ++i) {
        s.b[12 + i] = uint8_t(src >> (24 - 8 * i));
        s.b[16 + i] = uint8_t(dst >> (24 - 8 * i));
    }
    s.b[20] = uint8_t(sport >> 8); s.b[21] = uint8_t(sport);
    s.b[22] = uint8_t(dport >> 8); s.b[23] = uint8_t(dport);
    s.b[32] = 0x50; s.b[33] = flags;
    return s;
}

static void test_packets() {
    constexpr uint32_t Peer = 0x0a000202u;
    auto syn = segment(Peer, Link, 40000, 8080, 0x02);
    auto ack = segment(Peer, Link, 40000, 8080, 0x10);
    auto synack = segment(Link, Peer, 8080, 40000, 0x12);
    CHECK(ServerPacket(syn.b, 40, Link, Mask, 8080, false) && OpeningSegment(syn.b, 40));
    CHECK(ServerPacket(ack.b, 40, Link, Mask, 8080, false) && !OpeningSegment(ack.b, 40));
    CHECK(ServerPacket(synack.b, 40, Link, Mask, 8080, true) && !OpeningSegment(synack.b, 40));
    // No LAN listener ever opened, another port, another direction
    CHECK(!ServerPacket(syn.b, 40, Link, Mask, 0, false));
    CHECK(!ServerPacket(syn.b, 40, Link, Mask, 8081, false));
    CHECK(!ServerPacket(syn.b, 40, Link, Mask, 8080, true));
    CHECK(!ServerPacket(synack.b, 40, Link, Mask, 8080, false));
    // From the Internet or to another address
    auto far = segment(0x08080808u, Link, 40000, 8080, 0x02);
    CHECK(!ServerPacket(far.b, 40, Link, Mask, 8080, false));
    auto other = segment(Peer, 0x0a000210u, 40000, 8080, 0x02);
    CHECK(!ServerPacket(other.b, 40, Link, Mask, 8080, false));
    auto outward = segment(Link, 0x08080808u, 8080, 40000, 0x12);
    CHECK(!ServerPacket(outward.b, 40, Link, Mask, 8080, true));
    // Malformed: options, fragments, short, peer port zero, not TCP
    auto options = syn; options.b[0] = 0x46;
    CHECK(!ServerPacket(options.b, 40, Link, Mask, 8080, false));
    auto fragment = syn; fragment.b[6] = 0x20;
    CHECK(!ServerPacket(fragment.b, 40, Link, Mask, 8080, false));
    CHECK(!ServerPacket(syn.b, 39, Link, Mask, 8080, false));
    auto zero = segment(Peer, Link, 0, 8080, 0x02);
    CHECK(!ServerPacket(zero.b, 40, Link, Mask, 8080, false));
    auto udp = syn; udp.b[9] = 17;
    CHECK(!ServerPacket(udp.b, 40, Link, Mask, 8080, false));
}

static void test_role() {
    constexpr auto P = UserTcpProfile::PortcheckApplication;
    constexpr auto W = UserProcessContext::TcpWebServer;
    for (uint32_t op : {KOS_SC_TCP_LISTEN_IPV4, KOS_SC_TCP_ACCEPT, KOS_SC_TCP_CONNECT_IPV4, KOS_SC_TCP_POLL,
                        KOS_SC_TCP_READ, KOS_SC_TCP_WRITE, KOS_SC_TCP_CLOSE, KOS_SC_TCP_CANCEL})
        CHECK(kos::process::AllowsUserNetworkOp(op, false, P, W));
    // No DNS, no fixture selectors
    CHECK(!kos::process::AllowsUserNetworkOp(KOS_SC_DNS_START, false, P, W));
    CHECK(!kos::process::AllowsUserNetworkOp(KOS_SC_TEST_TCP_LISTEN, false, P, W));
    CHECK(!kos::process::AllowsUserNetworkOp(KOS_SC_TEST_TCP_OPEN, false, P, W));
    // Other roles of the normal image never listen
    for (uint8_t peer : {UserProcessContext::TcpBrowser, UserProcessContext::TcpIpinfo,
                         UserProcessContext::TcpPortcheck, uint8_t(0xff)})
        CHECK(!kos::process::AllowsUserNetworkOp(KOS_SC_TCP_LISTEN_IPV4, false, P, peer) &&
              !kos::process::AllowsUserNetworkOp(KOS_SC_TCP_ACCEPT, false, P, peer));
    // Any user with the verified image gets the role; the kernel decides by UID later
    const auto user = kos::process::AuthorizeUserNetworkOp(KOS_SC_TCP_LISTEN_IPV4, 7, User, true, false, P, W);
    CHECK(user.owner == (7u | kos::process::kIsolatedPidBit) && user.uid == User && user.peer == W);
    CHECK(!kos::process::AuthorizeUserNetworkOp(KOS_SC_TCP_LISTEN_IPV4, 7, User, false, false, P, W).owner);
    CHECK(!kos::process::AuthorizeUserNetworkOp(KOS_SC_TCP_LISTEN_IPV4, 7, 0xffffffffu, true, false, P, W).owner);
    // Portcheck keeps its root requirement
    CHECK(!kos::process::AuthorizeUserNetworkOp(KOS_SC_TCP_CONNECT_IPV4, 7, User, true, false, P,
                                               UserProcessContext::TcpPortcheck).owner);
}

static void test_mailbox() {
    using Box = BasicUserTcpMailbox<StreamSlots>;
    static_assert(Box::StreamSlots == 4 && Box::Slots == 5, "server mailbox layout");
    Box box;
    constexpr uint32_t owner = 11, other = 22;
    UserTcpCommand listen{};
    listen.op = UserTcpOp::Listen;
    listen.port = 8080;
    CHECK(!box.open_listener(owner, listen, User).handle);          // neither address nor 0.0.0.0
    listen.any_address = true;
    const auto l = box.open_listener(owner, listen, Root);
    CHECK(l.status == Box::ListenerOpen::Open && l.handle);
    CHECK(box.open_listener(other, listen, Root).status == Box::ListenerOpen::Busy);
    UserTcpCommand both = listen;
    both.ipv4 = LoopbackAddress;                                      // an address and 0.0.0.0
    CHECK(box.open_listener(other, both, Root).status == Box::ListenerOpen::Invalid);
    UserTcpJob job{};
    CHECK(box.take(Box::StreamSlots, job) && job.command.any_address);
    UserTcpReply ok{};
    CHECK(box.finish(job, ok));
    UserTcpReply reply{};
    uint32_t ticket{};
    CHECK(box.peek(owner, l.handle, reply, ticket) && box.acknowledge(owner, l.handle, ticket));
    // Accepted streams do not count as the owner's outgoing connect, and
    // fill every stream slot
    uint32_t children[StreamSlots]{};
    for (unsigned i = 0; i < StreamSlots; ++i) {
        UserTcpCommand accept{};
        accept.op = UserTcpOp::Accept;
        accept.timeout_ms = 1000;
        CHECK(box.submit(owner, l.handle, accept));
        CHECK(box.take(Box::StreamSlots, job));
        unsigned slot = 99;
        CHECK(box.finish_accept(job, slot, children[i]) && slot == i);
        CHECK(box.peek(owner, l.handle, reply, ticket) && reply.result == int32_t(children[i]));
        CHECK(box.acknowledge(owner, l.handle, ticket));
    }
    CHECK(box.owner_streams(owner) == StreamSlots && box.owner_streams(other) == 0);
    // A fifth connection finds no slot and keeps waiting
    UserTcpCommand accept{};
    accept.op = UserTcpOp::Accept;
    accept.timeout_ms = 1000;
    CHECK(box.submit(owner, l.handle, accept) && box.take(Box::StreamSlots, job));
    unsigned slot = 0;
    uint32_t handle = 0;
    CHECK(!box.finish_accept(job, slot, handle));
    // Another process cannot touch them
    CHECK(!box.owns(other, children[0]) && !box.cancel(other, children[0]));
    CHECK(box.cancel(owner, children[0]));
    // With a slot free, a connect by the same owner is its first outgoing one
    UserTcpJob abort{};
    CHECK(box.take(0, abort) && abort.command.op == UserTcpOp::Abort && box.finish(abort, {}));
    UserTcpCommand connect{};
    connect.op = UserTcpOp::Connect;
    connect.ipv4 = LoopbackAddress;
    connect.port = 8080;
    connect.timeout_ms = 1000;
    const auto c = box.open(owner, connect, Root);
    CHECK(c != 0);
    CHECK(box.cancel(owner, children[1]));
    CHECK(box.take(1, abort) && box.finish(abort, {}));
    CHECK(!box.open(owner, connect, Root));                          // one outgoing per owner
    auto any_connect = connect;
    any_connect.any_address = true;
    CHECK(!box.open(other, any_connect, Root));                      // not a connect field
    // Exit releases everything the owner holds
    box.owner_exited(owner);
    CHECK(!box.owns(owner, l.handle) && !box.owns(owner, c));
}

int main() {
    test_listen();
    test_peers_and_connect();
    test_packets();
    test_role();
    test_mailbox();
    std::printf("TCP server policy (#615): %s\n", failures ? "FAIL" : "PASS");
    return failures != 0;
}
