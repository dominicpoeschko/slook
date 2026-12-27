#pragma once

#include "std_lookup.hpp"

#if __has_include(<boost/asio.hpp>)
    #include <boost/asio.hpp>
#else
    #include <asio.hpp>
#endif

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <regex>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

#ifdef __linux__
    #include <ifaddrs.h>
    #include <sys/types.h>
#endif

namespace slook {

#if __has_include(<boost/asio.hpp>)
using ec       = boost::system::error_code;
namespace asio = boost::asio;
#else
using ec = asio::error_code;
#endif

// The host's own IPv4 addresses.
//
// This is a free function rather than a detail of MultiInterfaceAsioServer
// because every slook advertiser needs it: a Service that carries no address
// tells a client the name and port of something it has no way to reach. The
// server used it only to decide which interfaces to bind.
//
// Resolving host_name() is the portable answer and it is NOT sufficient on
// Linux, where it commonly yields 127.0.1.1 from /etc/hosts and nothing else -
// hence the getifaddrs pass. Loopback is filtered out by the caller, not here,
// so a caller that wants it can have it.
inline std::vector<asio::ip::address> localIpv4Addresses() {
    std::vector<asio::ip::address> ret;
#ifdef __linux__
    ifaddrs* ifaddr{};
    if(getifaddrs(&ifaddr) == -1) { return ret; }

    for(ifaddrs* ifa = ifaddr; ifa != nullptr; ifa = ifa->ifa_next) {
        if(ifa->ifa_addr == nullptr || ifa->ifa_addr->sa_family != AF_INET) { continue; }
        auto ipv4sockaddr = reinterpret_cast<sockaddr_in*>(ifa->ifa_addr);
        ret.emplace_back(asio::ip::address_v4(htonl(ipv4sockaddr->sin_addr.s_addr)));
    }

    freeifaddrs(ifaddr);
#endif
    return ret;
}

template<typename Log>
struct AsioServer : std::enable_shared_from_this<AsioServer<Log>> {
    using Service = StdService;

    AsioServer(asio::io_context&                ioc_,
               std::uint16_t                    port_,
               std::string_view                 multicastAddress_,
               std::optional<asio::ip::address> interfaceAddress_ = std::nullopt)
      : ioc{ioc_}
      , sendSocket{ioc}
      , recvSocket{ioc}
      , port{port_}
      , multicastAddress{std::move(multicastAddress_)}
      , interfaceAddress{std::move(interfaceAddress_)}
      , timer{ioc}
      , lookup{[this](std::optional<slook::Endpoint> const& to,
                      std::span<std::byte const>            data) { return send(to, data); }} {}

    void addService(Service const& newService) { lookup.addService(newService); }

    // Asks the group, or the one peer at `to`: one that listens on its own address, as a firmware does
    // (kvasir_net.hpp). This server hears the group only.
    template<typename Cb>
    void findServices(std::string_view               name,
                      Cb&&                           cb,
                      std::optional<Endpoint> const& to = std::nullopt) {
        lookup.findServices(name, std::forward<Cb>(cb), to);
    }

    void start() {
        try {
            resetTimer();
            initSocket();
            recv(recvSocket, groupData);
        } catch(std::exception const& e) {
            timer.cancel();
            Log{}("slook: stopping now {}", e.what());
        }
    }

private:
    using Clock = std::chrono::steady_clock;
    asio::ip::udp::endpoint multicastSendEndpoint;

    // A socket's next datagram and who sent it.
    struct Received {
        std::vector<std::byte>  bytes{};
        asio::ip::udp::endpoint from{};
    };

    Received groupData;   // what comes to the group: questions and announcements
    Received
         answerData;   // what comes to the port this side asks from: the answers to its questions
    bool answersAwaited{false};   // the sending socket has a port and is read

    // Counts the restarts: what was under way on the sockets before one is not this one's.
    unsigned generation{0};

    bool                                                                    sending{false};
    std::vector<std::pair<asio::ip::udp::endpoint, std::vector<std::byte>>> openSendData;

    asio::io_context&                 ioc;
    asio::ip::udp::socket             sendSocket;
    asio::ip::udp::socket             recvSocket;
    std::uint16_t                     port;
    std::string                       multicastAddress;
    std::optional<asio::ip::address>  interfaceAddress;
    asio::basic_waitable_timer<Clock> timer;
    StdLookup                         lookup;

    static constexpr auto timeoutInterval = std::chrono::seconds{15};

    void timeout(ec error) {
        if(error != asio::error::operation_aborted) {
            Log{}("slook: timeout restarting now");
            restart();
        }
    }

    void resetTimer() {
        timer.expires_at(Clock::now() + timeoutInterval);
        timer.async_wait([self = this->shared_from_this()](auto error) { self->timeout(error); });
    }

    void initSocket() {
        auto const groupAddress = asio::ip::make_address(multicastAddress);

#ifdef _WIN32
        auto const defaultBindAddress = asio::ip::udp::v4();
#else
        auto const& defaultBindAddress = groupAddress;
#endif
        auto const sendEndpoint = [&]() {
            if(interfaceAddress) { return asio::ip::udp::endpoint(*interfaceAddress, port); }
            return asio::ip::udp::endpoint(defaultBindAddress, port);
        }();

        sendSocket.open(sendEndpoint.protocol());
        if(interfaceAddress) {
            sendSocket.set_option(
              asio::ip::multicast::outbound_interface(interfaceAddress->to_v4()));
        }
        sendSocket.set_option(asio::ip::multicast::enable_loopback(true));

        auto recvEndpoint = asio::ip::udp::endpoint(defaultBindAddress, port);

        recvSocket.open(recvEndpoint.protocol());

        recvSocket.set_option(asio::socket_base::reuse_address{true});
        recvSocket.set_option(asio::socket_base::broadcast{true});
        if(interfaceAddress) {
            recvSocket.set_option(
              asio::ip::multicast::join_group{groupAddress.to_v4(), interfaceAddress->to_v4()});
        } else {
            recvSocket.set_option(asio::ip::multicast::join_group{groupAddress});
        }
        recvSocket.bind(recvEndpoint);

        multicastSendEndpoint = asio::ip::udp::endpoint(groupAddress, port);

        Log{}("slook: starting on {}", sendEndpoint.address().to_string());
    }

    void restart() {
        sendSocket.cancel();
        sendSocket = asio::ip::udp::socket{ioc};
        recvSocket.cancel();
        recvSocket     = asio::ip::udp::socket{ioc};
        answersAwaited = false;
        ++generation;
        start();
    }

    void startSend() {
        sending = true;
        sendSocket.async_send_to(
          asio::buffer(openSendData.front().second),
          openSendData.front().first,
          [self = this->shared_from_this(), of = generation](auto error, auto) {
              self->openSendData.erase(self->openSendData.begin());
              self->handleSend(error, of);
          });
    }

    static slook::Endpoint toSlook(asio::ip::udp::endpoint const& from) {
        auto const octets = [](auto const& bytes) {
            std::array<std::byte, std::tuple_size_v<std::remove_cvref_t<decltype(bytes)>>> out{};
            std::ranges::transform(bytes, out.begin(), [](auto x) { return std::byte(x); });
            return out;
        };
        return slook::Endpoint{.address
                               = from.address().is_v4()
                                 ? slook::IPAddress{octets(from.address().to_v4().to_bytes())}
                                 : slook::IPAddress{octets(from.address().to_v6().to_bytes())},
                               .port = from.port()};
    }

    static asio::ip::udp::endpoint toAsio(slook::Endpoint const& to) {
        return std::visit(
          [&](auto const& octets) {
              using Address
                = std::conditional_t<std::tuple_size_v<std::remove_cvref_t<decltype(octets)>> == 4,
                                     asio::ip::address_v4,
                                     asio::ip::address_v6>;
              typename Address::bytes_type bytes{};
              std::ranges::transform(octets, bytes.begin(), [](std::byte x) {
                  return std::to_integer<unsigned char>(x);
              });
              return asio::ip::udp::endpoint{Address{bytes}, to.port};
          },
          to.address);
    }

    void handleReceive(asio::ip::udp::socket& socket,
                       Received&              received,
                       ec                     error,
                       std::size_t            bytesRecvd,
                       unsigned               of) {
        // from a socket that is gone: its successor is read already, into the same place
        if(of != generation) { return; }
        if(!error) {
            lookup.messageCallback(toSlook(received.from),
                                   std::span<std::byte const>{received.bytes.data(), bytesRecvd});
            resetTimer();
            recv(socket, received);
        } else if(error == asio::error::connection_reset
                  || error == asio::error::connection_refused)
        {
            // Windows says here that nobody listens any more where an answer went; the socket is fine
            recv(socket, received);
        } else if(error != asio::error::operation_aborted) {
            Log{}("slook: {}", error.message());
            restart();
        }
    }

    // A datagram that did not go is lost, and the next one goes: where an answer goes to is the asker's word, so a
    // refused one says nothing about the socket. One that is really dead hears nothing either: timeout().
    void handleSend(ec       error,
                    unsigned of) {
        sending = false;
        if(error) {
            if(error != asio::error::operation_aborted) { Log{}("slook: {}", error.message()); }
        } else if(!answersAwaited && of == generation) {
            // its first datagram gave the socket its port: from now on answers may come there
            answersAwaited = true;
            recv(sendSocket, answerData);
        }
        if(!openSendData.empty()) { startSend(); }
    }

    void recv(asio::ip::udp::socket& socket,
              Received&              received) {
        // what any peer may send (slook_types.hpp); a longer datagram arrives cut short and its
        // decode fails for the bytes missing
        received.bytes.resize(maxDatagramBytes);
        socket.async_receive_from(
          asio::buffer(received.bytes),
          received.from,
          [self = this->shared_from_this(), &socket, &received, of = generation](auto error,
                                                                                 auto s) {
              self->handleReceive(socket, received, error, s, of);
          });
    }

    // Always true: the queue has no bound, so it has taken the datagram and Lookup owes nobody a repeat. That says
    // nothing of the wire: what the socket refuses later is logged and lost (handleSend), as any datagram may be.
    bool send(std::optional<slook::Endpoint> const& to,
              std::span<std::byte const>            data) {
        openSendData.emplace_back(to ? toAsio(*to) : multicastSendEndpoint,
                                  std::vector<std::byte>{data.begin(), data.end()});
        if(!sending) { startSend(); }
        return true;
    }
};

template<typename Log>
struct MultiInterfaceAsioServer : std::enable_shared_from_this<MultiInterfaceAsioServer<Log>> {
private:
    using Server_t = AsioServer<Log>;

public:
    using Service  = Server_t::Service;
    using Callback = std::function<void(Service const&, Endpoint const&)>;

    MultiInterfaceAsioServer(asio::io_context& ioc_,
                             std::uint16_t     port_,
                             std::string_view  multicastAddress_)
      : ioc{ioc_}
      , port{port_}
      , multicastAddress{multicastAddress_}
      , resolveTimer{ioc}
      , resolver{ioc} {}

    void addService(Service const& newService) {
        for(auto& server : servers) {
            auto s = server.second.lock();
            if(s) { s->addService(newService); }
        }
        services.insert(newService);
    }

    // Asked on every interface there is, and on each that is found later: before the first look at the interfaces
    // there is none.
    void findServices(std::string_view name,
                      Callback const&  cb) {
        for(auto& server : servers) {
            auto s = server.second.lock();
            if(s) { s->findServices(name, cb); }
        }
        questions.insert_or_assign(std::string{name}, cb);
    }

    void start() { resolveAndAdd(); }

    [[nodiscard]] std::vector<std::string> interfaceIps() const {
        std::vector<std::string> ips;
        ips.reserve(servers.size());
        for(auto const& [ip, s] : servers) { ips.push_back(ip); }
        return ips;
    }

private:
    using Clock = std::chrono::steady_clock;
    asio::io_context&                              ioc;
    std::uint16_t                                  port;
    std::string                                    multicastAddress;
    asio::basic_waitable_timer<Clock>              resolveTimer;
    asio::ip::tcp::resolver                        resolver;
    std::set<Service>                              services;
    std::map<std::string, Callback, std::less<>>   questions;
    std::map<std::string, std::weak_ptr<Server_t>> servers;

    static constexpr auto resolveInterval = std::chrono::seconds{5};

    void resolveAndAdd() {
        // resolver::query was deprecated in Boost 1.66 and is gone since 1.87; the host/service
        // overload is the replacement. An empty service string is still what we want - we only
        // ever look at the addresses.
        resolver.async_resolve(
          asio::ip::host_name(),
          "",
          [self = this->shared_from_this()](auto error, auto const& endpoints) {
              std::regex const ipv4Regex{
                R"(^(?:(?:25[0-5]|2[0-4][0-9]|[01]?[0-9][0-9]?)\.){3}(?:25[0-5]|2[0-4][0-9]|[01]?[0-9][0-9]?)$)"};

              std::set<asio::ip::address> interfaces{};
              if(error) {
                  Log{}("slook error: resolve failed {}", error.message());
              } else {
                  for(auto const& endpoint : endpoints) {
                      std::string ip = endpoint.endpoint().address().to_string();
                      if(!endpoint.endpoint().address().is_loopback()
                         && endpoint.endpoint().address().is_v4()
                         && std::regex_match(ip, ipv4Regex))
                      {
                          interfaces.insert(endpoint.endpoint().address());
                      }
                  }
              }

#ifdef __linux__
              auto const fallbackInterfaces = localIpv4Addresses();
              for(auto const& interface : fallbackInterfaces) {
                  std::string ip = interface.to_string();
                  if(!interface.is_loopback() && interface.is_v4()
                     && std::regex_match(ip, ipv4Regex))
                  {
                      interfaces.insert(interface);
                  }
              }
#endif

              for(auto const& interface : interfaces) {
                  if(!self->servers.contains(interface.to_string())) {
                      auto slookServer = std::make_shared<Server_t>(self->ioc,
                                                                    self->port,
                                                                    self->multicastAddress,
                                                                    interface);
                      slookServer->start();
                      for(auto const& service : self->services) {
                          slookServer->addService(service);
                      }
                      for(auto const& [name, cb] : self->questions) {
                          slookServer->findServices(name, cb);
                      }
                      self->servers[interface.to_string()] = slookServer;
                  }
              }

              std::erase_if(self->servers,
                            [](auto const& slookServer) { return slookServer.second.expired(); });

              self->resolveTimer.expires_at(Clock::now() + resolveInterval);
              self->resolveTimer.async_wait([innerSelf = self->shared_from_this()](auto ec1) {
                  if(!ec1) {
                      innerSelf->resolveAndAdd();
                  } else {
                      Log{}("slook error: {}", ec1.message());
                  }
              });
          });
    }
};

}   // namespace slook
