#include <net/user_tcp_mailbox.hpp>

using Mailbox = kos::net::UserTcpMailbox;
using Op = Mailbox::Op;
#define CHECK(x) do { if (!(x)) return __LINE__; } while (0)

int main() {
    Mailbox box;
    Mailbox::Command connect{};
    connect.op = Op::Connect;
    connect.ipv4 = 0x0a000264u;
    connect.port = 19000;
    connect.timeout_ms = 900;
    CHECK(!box.open(0, connect));
    auto bad = connect;
    bad.timeout_ms = 5001;
    CHECK(!box.open(11, bad));
    const auto a = box.open(11, connect, 21);
    CHECK(a && !box.open(11, connect));
    const auto b = box.open(22, connect, 22);
    CHECK(b && b != a && !box.open(33, connect));
    Mailbox::Job x{}, y{};
    CHECK(box.take(0, x) && box.take(1, y) && !box.take(1, y));
    CHECK(x.handle == a && y.handle == b);
    uint32_t uid{};
    CHECK(box.diagnostic_owner(0, a, uid) && uid == 21);
    CHECK(box.diagnostic_owner(1, b, uid) && uid == 22);
    CHECK(!box.diagnostic_owner(0, b, uid) && !box.diagnostic_owner(2, a, uid));
    CHECK(box.finish(y, {}) && box.finish(x, {}));
    CHECK(!box.finish(x, {}));
    Mailbox::Reply reply{};
    uint32_t ticket{};
    CHECK(!box.peek(22, a, reply, ticket));
    CHECK(!box.cancel(22, a));
    CHECK(box.peek(11, a, reply, ticket));
    CHECK(!box.acknowledge(11, a, ticket + 1));
    CHECK(box.acknowledge(11, a, ticket));
    CHECK(box.peek(22, b, reply, ticket) && box.acknowledge(22, b, ticket));

    Mailbox::Command read{};
    read.op = Op::Read;
    read.count = Mailbox::MaxBytes + 1;
    CHECK(!box.submit(11, a, read));
    read.count = 8;
    CHECK(!box.submit(22, a, read));
    CHECK(box.submit(11, a, read));
    CHECK(!box.submit(11, a, read));
    CHECK(box.take(0, x));
    reply.result = reply.count = 9;
    CHECK(!box.finish(x, reply));
    reply.result = reply.count = 3;
    reply.bytes[2] = 123;
    CHECK(box.finish(x, reply));
    reply = {};
    CHECK(box.peek(11, a, reply, ticket));
    CHECK(reply.result == 3 && reply.bytes[2] == 123);
    CHECK(box.peek(11, a, reply, ticket));
    CHECK(box.acknowledge(11, a, ticket));

    CHECK(box.submit(11, a, read) && box.take(0, x));
    box.owner_exited(11);
    CHECK(!box.diagnostic_owner(0, a, uid));
    CHECK(!box.finish(x, reply) && !box.peek(11, a, reply, ticket));
    CHECK(!box.open(33, connect)); // no reuse before worker cleanup
    CHECK(box.take(0, y) && y.command.op == Op::Abort);
    CHECK(!box.finish(x, reply) && box.finish(y, {}));
    const auto c = box.open(33, connect);
    CHECK(c && c != a && c != b);
    CHECK(!box.diagnostic_owner(0, a, uid) && !box.diagnostic_owner(0, c, uid));
    CHECK(!box.finish(y, {}) && !box.cancel(33, a));
    CHECK(box.cancel(33, c) && box.take(0, x) && x.command.op == Op::Abort && box.finish(x, {}));

    Mailbox::Command close{};
    close.op = Op::Close;
    CHECK(box.submit(22, b, close) && box.take(1, y) && box.finish(y, {}));
    CHECK(!box.diagnostic_owner(1, b, uid));
    CHECK(box.peek(22, b, reply, ticket) && box.acknowledge(22, b, ticket));
    CHECK(!box.submit(22, b, read));
    CHECK(box.take(1, y) && y.command.op == Op::Abort && box.finish(y, {}));
    Mailbox::Command listen{};
    listen.op = Op::Listen;
    listen.ipv4 = 0x0a00024du;
    listen.port = 19010;
    auto server = box.open(44, listen, 24);
    CHECK(server && !box.open(55, listen));
    CHECK(box.take(Mailbox::StreamSlots, x) && box.finish(x, {}));
    CHECK(box.peek(44, server, reply, ticket) && box.acknowledge(44, server, ticket));
    CHECK(!box.submit(44, server, read));
    Mailbox::Command accept{};
    accept.op = Op::Accept;
    accept.timeout_ms = 5000;
    CHECK(!box.submit(55, server, accept) && box.submit(44, server, accept));
    CHECK(box.take(Mailbox::StreamSlots, x));
    CHECK(!box.finish(x, {})); // only the worker's allocation path may publish a child
    unsigned slot{};
    uint32_t accepted_handle = 0;
    CHECK(box.finish_accept(x, slot, accepted_handle) && slot == 0 && !box.finish_accept(x, slot, accepted_handle));
    CHECK(box.peek(44, server, reply, ticket) && reply.result > 0);
    const auto first = uint32_t(reply.result);
    CHECK(!box.owns(44, first) && !box.submit(44, first, read));
    CHECK(accepted_handle == first);
    CHECK(!box.diagnostic_owner(0, first, uid));
    CHECK(!box.acknowledge(44, server, ticket + 1));
    CHECK(box.acknowledge(44, server, ticket));
    CHECK(box.owns(44, first) && !box.owns(55, first) && !box.submit(44, first, accept));
    CHECK(box.diagnostic_owner(0, first, uid) && uid == 24);
    CHECK(box.submit(44, server, accept) && box.take(Mailbox::StreamSlots, y));
    CHECK(box.finish_accept(y, slot, accepted_handle) && slot == 1);
    CHECK(box.peek(44, server, reply, ticket) && reply.result > 0);
    const auto second = uint32_t(reply.result);
    CHECK(first != second && box.acknowledge(44, server, ticket));
    CHECK(box.submit(44, server, accept) && box.take(Mailbox::StreamSlots, y));
    CHECK(!box.finish_accept(y, slot, accepted_handle));
    Mailbox::Reply timeout{};
    timeout.result = -110;
    CHECK(box.finish(y, timeout) && box.peek(44, server, reply, ticket));
    CHECK(reply.result == timeout.result && box.acknowledge(44, server, ticket));
    CHECK(box.cancel(44, second) && box.take(1, x) && box.finish(x, {}));
    CHECK(box.submit(44, server, accept) && box.take(Mailbox::StreamSlots, y));
    CHECK(box.finish_accept(y, slot, accepted_handle) && slot == 1 && box.peek(44, server, reply, ticket));
    const auto hidden = uint32_t(reply.result);
    CHECK(hidden != second && !box.owns(44, hidden));
    CHECK(accepted_handle == hidden);
    CHECK(!box.diagnostic_owner(1, hidden, uid));
    CHECK(box.cancel(44, server) && !box.acknowledge(44, server, ticket));
    CHECK(box.owns(44, first)); // closing a listener preserves published streams
    CHECK(box.diagnostic_owner(0, first, uid) && uid == 24);
    CHECK(!box.open(55, listen) && box.take(1, x) && x.command.op == Op::Abort);
    CHECK(box.finish(x, {}) && box.take(Mailbox::StreamSlots, x) && box.finish(x, {}));
    const auto rebound = box.open(55, listen);
    CHECK(rebound && rebound != server && !box.finish_accept(y, slot, accepted_handle));
    box.owner_exited(44);
    CHECK(!box.owns(44, first) && box.take(0, x) && box.finish(x, {}));
    CHECK(box.owns(55, rebound));

    return 0;
}
