#pragma once

// slook over the Kvasir software TCP/IP stack (Kvasir::Net, kvasir_devices src/kvasir/Net).
//
// It speaks to the software stack, so it works on every driver the stack runs
// on - W5500 MACRAW, CYW43439 radio, anything else that feeds it frames - and it
// inherits the stack's
// dual-stack addressing and multicast group handling instead of reimplementing
// them.
//
// Shape is modelled on Net/Mdns.hpp, which solves the same problem (a
// responder on a well-known multicast group): open a UDP port, join the group,
// drain it from the main loop, answer. Nothing here blocks or allocates.

#include <cstddef>
#include <cstdint>
#include <kvasir/Net/Handles.hpp>
#include <kvasir/Util/StaticFunction.hpp>
#include <kvasir/Util/StaticString.hpp>
#include <kvasir/Util/StaticVector.hpp>
#include <optional>
#include <slook/slook.hpp>
#include <span>
#include <string_view>

namespace slook {

template<typename Stack, typename Clock, std::size_t MaxServices = 2, std::size_t MaxCallbacks = 1>
struct KvasirNetServer {
    template<typename T, std::size_t S>
    using Vec = Kvasir::StaticVector<T, S>;

    template<std::size_t S>
    using Str = Kvasir::StaticString<S>;

    using time_point = typename Clock::time_point;

    using Lookup_t = slook::Lookup<
      Vec,
      Str,
      Kvasir::
        StaticFunction<bool(std::optional<slook::Endpoint> const&, std::span<std::byte const>), 16>,
      Kvasir::StaticFunction<void(slook::Service<Str, Vec> const&, slook::Endpoint const&), 16>,
      MaxServices,
      MaxCallbacks>;

    using Service = typename Lookup_t::Service;

    explicit KvasirNetServer(Stack&        stack,
                             std::uint16_t port  = defaultPort,
                             char const*   group = defaultGroup)
      : stack_{stack}
      , port_{port}
      , group_{group}
      , lookup_{[this](std::optional<slook::Endpoint> const& to,
                       std::span<std::byte const>            data) { return send(to, data); }} {}

    bool start() {
        if(started_) { return true; }
        // As every service that asks and answers: a question for all our services has several answers, which on a bulk
        // port are a source's traffic, held to a part of the driver's staging ring.
        socket_ = stack_.openUdp(port_, Kvasir::Net::PortClass::service);
        if(!socket_) { return false; }
        // Without the join the IP layer drops datagrams addressed to the group
        // even though the driver's MAC filter already let the frames through.
        (void)stack_.joinMulticast(Kvasir::Net::Ipv4Address{group_});
        started_ = true;
        return true;
    }

    [[nodiscard]] bool started() const { return started_; }

    // Give the sockets back - after a link change the handles a previous link
    // held are stale, and open_udp() on a port still held by one of them fails.
    void stop() {
        socket_  = Kvasir::Net::UdpSocket<Stack>{};
        started_ = false;
    }

    void service() {
        if(!started_) { return; }
        drain();
        lookup_.sendOwed();
    }

    // Announce `name` on `port`, carrying whatever addresses the stack
    // currently holds and what `info` says of the service (infoOf()). Safe and cheap to call every pass: slook::Lookup
    // compares against what it already published and only puts a Response on
    // the wire when something actually changed - which is exactly what makes
    // a DHCP renewal into a new announcement without any extra bookkeeping
    // here. False while the link has not taken it: service() offers it again,
    // and so does the next call. Out of line: a loop calls it every few
    // seconds, and need not hold its code nor its Service on the stack.
    [[gnu::noinline]] bool announce(std::string_view name,
                                    std::uint16_t    servicePort,
                                    Protocol         protocol,
                                    Info<Vec> const& info = {}) {
        if(!started_) { return false; }

        Service s;
        s.name     = name;
        s.port     = servicePort;
        s.protocol = protocol;
        s.info     = info;
        addAddresses(s);
        // An announcement with no address in it tells a client nothing it can
        // connect to, so hold it back until the stack has one.
        if(s.addresses.empty()) { return false; }

        return lookup_.addService(s);
    }

    // The same with a struct of the application's as the info.
    template<typename About>
    bool announce(std::string_view name,
                  std::uint16_t    servicePort,
                  Protocol         protocol,
                  About const&     about) {
        return announce(name, servicePort, protocol, infoOf<Vec>(about));
    }

    // False if the service table is full or the service does not fit a datagram -
    // see slook::Lookup::addService.
    bool addService(Service const& s) { return lookup_.addService(s); }

    template<typename Cb>
    bool findServices(std::string_view               name,
                      Cb&&                           cb,
                      std::optional<Endpoint> const& to = std::nullopt) {
        static_assert(MaxCallbacks > 0, "findServices needs MaxCallbacks > 0");
        return lookup_.findServices(name, std::forward<Cb>(cb), to);
    }

    [[nodiscard]] std::uint32_t received() const { return received_; }

    [[nodiscard]] std::uint32_t sent() const { return sent_; }

    [[nodiscard]] std::uint32_t sendFailures() const { return sendFailures_; }

private:
    Stack&                        stack_;
    std::uint16_t                 port_;
    char const*                   group_;
    Kvasir::Net::UdpSocket<Stack> socket_{};
    Lookup_t                      lookup_;
    bool                          started_{false};
    std::uint32_t                 received_{0};
    std::uint32_t                 sent_{0};
    std::uint32_t                 sendFailures_{0};

    // Bound, like every other drain loop in this application: with a peer
    // multicasting flat out an unbounded `while(receive())` never returns to
    // the driver's poll() and the device leaves the network entirely.
    static constexpr int maxPerPass = 4;

    // Out of line: its buffer belongs on the stack only while a pass reads; inlined into the caller's loop it stayed in that loop's frame for good, under
    // every other path of the loop - a network core's deepest one among them.
    [[gnu::noinline]] void drain() {
        // slook::maxDatagramBytes: what any peer may send, so nothing a peer could build is cut short
        std::array<std::byte, maxDatagramBytes> buf{};
        for(int i = 0; i < maxPerPass; ++i) {
            auto const rx = socket_.receive(std::span<std::byte>{buf});
            if(!rx) { return; }
            ++received_;
            lookup_.messageCallback(
              Endpoint{.address = toSlook(rx->from.ip), .port = rx->from.port},
              std::span<std::byte const>{rx->data.data(), rx->data.size()});
        }
    }

    static slook::IPAddress toSlook(Kvasir::Net::IpAddr const& ip) {
        if(ip.isV4()) {
            slook::IPv4Address a{};
            auto const&        o = ip.v4().octets;
            std::ranges::copy(o, a.begin());
            return a;
        }
        slook::IPv6Address a{};
        auto const&        o = ip.v6().bytes;
        std::ranges::copy(o, a.begin());
        return a;
    }

    void addAddresses(Service& s) const {
        auto const& host = stack_.host;
        if(host.hasIp()) {
            slook::IPv4Address a{};
            std::ranges::copy(host.ip.octets, a.begin());
            s.addresses.push_back(slook::IPAddress{a});
        }
        // The link-local is published too, and deliberately: on a bench LAN
        // with no RA/DHCPv6 server it is the only IPv6 address the device has,
        // and it is reachable from anything on the same link.
        auto const pushV6 = [&](Kvasir::Net::Ipv6Address const& v6) {
            if(std::ranges::all_of(v6.bytes, [](std::byte b) { return b == std::byte{0}; })) {
                return;
            }
            if(s.addresses.size() >= s.addresses.max_size()) { return; }
            slook::IPv6Address a{};
            std::ranges::copy(v6.bytes, a.begin());
            s.addresses.push_back(slook::IPAddress{a});
        };
        pushV6(host.v6LinkLocal);
        // Every autoconfigured address, not only the preferred one. A peer that
        // discovered us on a prefix now deprecated still has to be able to
        // reach us on it, which is the whole reason a deprecated address stays
        // usable while a renumbering completes.
        for(auto const& entry : host.v6Addresses) {
            if(entry.inUse && !entry.tentative) { pushV6(entry.address); }
        }
    }

    bool send(std::optional<slook::Endpoint> const& to,
              std::span<std::byte const>            data) {
        // Asked first: what waits for room is offered in every pass, and each refusal would be counted as a datagram
        // lost.
        if(!socket_.roomToSend()) { return false; }

        Kvasir::Net::UdpEndpoint dst{};
        dst.port = to ? to->port : port_;
        if(!to) {
            dst.ip = Kvasir::Net::IpAddr{Kvasir::Net::Ipv4Address{group_}};
        } else if(std::holds_alternative<slook::IPv4Address>(to->address)) {
            auto const&              a = std::get<slook::IPv4Address>(to->address);
            Kvasir::Net::Ipv4Address v4{};
            std::ranges::copy(a, v4.octets.begin());
            dst.ip = Kvasir::Net::IpAddr{v4};
        } else {
            auto const&              a = std::get<slook::IPv6Address>(to->address);
            Kvasir::Net::Ipv6Address v6{};
            std::ranges::copy(a, v6.bytes.begin());
            dst.ip = Kvasir::Net::IpAddr{v6};
        }

        auto const result = socket_.sendTo(dst, data);
        if(Kvasir::Net::ok(result)) {
            ++sent_;
            return true;
        }
        ++sendFailures_;
        // An asker without a way back (off-link and no router, or a source made up) is refused in every pass to come:
        // its answer is lost, not owed. The group has a way as soon as there is an address.
        return to && result == Kvasir::Net::SendResult::refused;
    }
};

}   // namespace slook
