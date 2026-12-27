// slook's servers over asio (slook/boost_asio.hpp), the PC's side: every member compiles, what a server without a
// started socket is asked stays with it, and on this machine's loopback a question gets its answer. Nothing goes to a
// network.
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <format>
#include <functional>
#include <memory>
#include <optional>
#include <slook/boost_asio.hpp>
#include <span>
#include <string>
#include <string_view>
#include <utility>

// Not in an unnamed namespace: a template argument of the reflected message types, whose names glaze looks up.
struct Log {
    template<typename... Ts>
    void operator()(std::format_string<Ts...> text,
                    Ts&&... values) const {
        std::puts(std::format(text, std::forward<Ts>(values)...).c_str());
    }
};

template struct slook::AsioServer<Log>;
template struct slook::MultiInterfaceAsioServer<Log>;

namespace {

using namespace slook;   // its `asio` is Boost's or the standalone one

constexpr std::uint16_t    port  = 7331;
constexpr std::string_view group = "239.255.0.1";

template<typename Server>
void asked() {
    asio::io_context ioc;
    auto const       server = std::make_shared<Server>(ioc, port, group);

    typename Server::Service service;
    service.name     = "service";
    service.port     = 1;
    service.protocol = slook::Protocol::tcp;
    service.addresses.push_back(
      slook::IPv4Address{std::byte{192}, std::byte{0}, std::byte{2}, std::byte{1}});
    server->addService(service);
    server->addService(service);
    server->findServices("#", [](typename Server::Service const&, slook::Endpoint const&) {});
}

constexpr slook::IPv4Address loopback{std::byte{127}, std::byte{0}, std::byte{0}, std::byte{1}};

// How long a run may take that ends as soon as it has what it waits for.
constexpr std::chrono::seconds most{10};

using Server = slook::AsioServer<Log>;

// A peer that hears no group, only what is sent to its own port: the question names it, and its answer goes to where
// the question came from.
bool oneIsAsked() {
    asio::io_context      ioc;
    asio::ip::udp::socket peer{
      ioc,
      {asio::ip::address_v4::loopback(), 0}
    };
    slook::Endpoint const at{.address = loopback, .port = peer.local_endpoint().port()};

    asio::ip::udp::endpoint asker;
    slook::StdLookup        lookup{
      [&](std::optional<slook::Endpoint> const& to, std::span<std::byte const> data) {
          if(to) { peer.send_to(asio::buffer(data.data(), data.size()), asker); }
          return true;
      }};
    slook::StdService service;
    service.name     = "peer";
    service.port     = 1;
    service.protocol = slook::Protocol::tcp;
    lookup.addService(service);

    std::array<std::byte, slook::maxDatagramBytes> in{};
    peer.async_receive_from(asio::buffer(in), asker, [&](auto error, std::size_t size) {
        if(!error) {
            lookup.messageCallback(slook::Endpoint{.address = loopback, .port = asker.port()},
                                   std::span{in}.first(size));
        }
    });

    std::optional<slook::Endpoint> from;
    auto const server = std::make_shared<Server>(ioc, 0, group, asio::ip::address_v4::loopback());
    server->start();
    server->findServices(
      "peer",
      [&](Server::Service const&, slook::Endpoint const& who) {
          from = who;
          ioc.stop();
      },
      at);
    ioc.run_for(most);
    return from == at;
}

// Two servers on the loopback's group: the one that asks after the other's announcement is gone hears its answer.
bool theGroupIsAsked() {
    asio::io_context ioc;
    // a port of its own, so that no other slook on this machine answers
    std::uint16_t const ownPort = [&] {
        asio::ip::udp::socket const any{
          ioc,
          {asio::ip::address_v4::loopback(), 0}
        };
        return any.local_endpoint().port();
    }();
    auto const make = [&] {
        auto server
          = std::make_shared<Server>(ioc, ownPort, group, asio::ip::address_v4::loopback());
        server->start();
        return server;
    };
    auto const      has = make();
    Server::Service service;
    service.name     = "has";
    service.port     = 2;
    service.protocol = slook::Protocol::tcp;
    has->addService(service);
    while(ioc.poll() != 0) {}   // the announcement is out, nobody there to hear it

    bool       found = false;
    auto const asks  = make();
    asks->findServices("#", [&](Server::Service const& s, slook::Endpoint const&) {
        found = s.name == "has" && s.port == 2;
        ioc.stop();
    });
    ioc.run_for(most);
    return found;
}

// Datagrams the machine refuses to send (port 0 is nobody's), as the answer to a question from there is, in front of
// and among ones that go: each of the others still arrives.
bool aRefusedDatagramCostsNoOther() {
    asio::io_context      ioc;
    asio::ip::udp::socket peer{
      ioc,
      {asio::ip::address_v4::loopback(), 0}
    };
    slook::Endpoint const good{.address = loopback, .port = peer.local_endpoint().port()};
    slook::Endpoint const bad{.address = loopback, .port = 0};

    int                                            arrived = 0;
    std::array<std::byte, slook::maxDatagramBytes> in{};
    asio::ip::udp::endpoint                        from;
    std::function<void()> const                    listen = [&] {
        peer.async_receive_from(asio::buffer(in), from, [&](auto error, std::size_t) {
            if(error) { return; }
            if(++arrived == 3) { ioc.stop(); }
            listen();
        });
    };
    listen();

    auto const server = std::make_shared<Server>(ioc, 0, group, asio::ip::address_v4::loopback());
    server->start();
    for(auto const& to : {bad, good, bad, bad, good, bad, good}) {
        server->findServices("#", [](Server::Service const&, slook::Endpoint const&) {}, to);
    }
    ioc.run_for(most);
    return arrived == 3;
}

}   // namespace

int main() {
    asked<slook::AsioServer<Log>>();
    asked<slook::MultiInterfaceAsioServer<Log>>();
    bool const one = oneIsAsked();
    std::puts(one ? "one peer asked: answered" : "FAILED: one peer asked, no answer");
    bool const all = theGroupIsAsked();
    std::puts(all ? "the group asked: answered" : "FAILED: the group asked, no answer");
    bool const others = aRefusedDatagramCostsNoOther();
    std::puts(others ? "a refused datagram: the others arrive"
                     : "FAILED: a refused datagram took others with it");
    return one && all && others ? 0 : 1;
}
