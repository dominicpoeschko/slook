#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <variant>

namespace slook {

static constexpr std::size_t maxNameSize = 128;
static constexpr std::size_t maxAddreses = 16;

// The most a service says of itself beside its name, addresses and port (Info below).
static constexpr std::size_t maxInfoBytes = 192;

// Where slook's questions and announcements go: a group of the IPv4 Local Scope, 239.255.0.0/16
// (RFC 2365 6.1), which does not leave the site.
inline constexpr std::uint16_t defaultPort  = 7331;
inline constexpr char const*   defaultGroup = "239.255.13.37";

// The largest slook datagram anyone builds or accepts: the send buffer, every receive buffer, and the
// bound a fixed-capacity Datagram's largest encoding is checked against (slook.hpp). One number, so a
// receiver never drops a datagram a sender was able to build.
static constexpr std::size_t maxDatagramBytes = 1024;

using IPv4Address = std::array<std::byte, 4>;
using IPv6Address = std::array<std::byte, 16>;
using IPAddress   = std::variant<IPv4Address, IPv6Address>;

// One end of a datagram: who asked, who answered, whom to ask.
struct Endpoint {
    IPAddress     address{};
    std::uint16_t port{};

    bool operator==(Endpoint const&) const = default;
};

// The underlying type is pinned because aglio serialises an enum as sizeof(enum) bytes, so without
// it the WIRE FORMAT depends on the compiler: arm-none-eabi-gcc defaults to -fshort-enums (AAPCS) and
// sent one byte, clang and every host build send four, and neither could read the other's answer.
enum class Protocol : std::uint32_t { tcp, udp };

static_assert(sizeof(Protocol) == 4,
              "slook wire format: Protocol is four bytes on every compiler");

// What a service says of itself beyond its port: a struct of the application's, as its aglio bytes and
// the shape they have (slook.hpp's infoOf() and readInfo()). slook carries it and does not look into it, so
// a peer that knows the struct by another shape still has the service's name, addresses and port.
// Empty: the service says nothing more.
template<template<typename, std::size_t> typename Vector>
struct Info {
    std::uint64_t                   shape{};
    Vector<std::byte, maxInfoBytes> bytes{};
    auto                            operator<=>(Info const&) const = default;
};

// A plain aggregate on purpose: aglio reflects the members through glaze, so this declaration IS
// the wire format. It used to need a hand-written TypeDescriptorGen alongside it, which was a
// second place for the field list to drift out of sync.
template<template<std::size_t> typename String, template<typename, std::size_t> typename Vector>
struct Service {
    String<maxNameSize>            name;
    Vector<IPAddress, maxAddreses> addresses;
    std::uint16_t                  port;
    Protocol                       protocol;
    Info<Vector>                   info;
    auto                           operator<=>(Service const&) const = default;
};

// No format_as for Protocol: aglio pulls in enchantum, whose formatter matches EVERY enum, so a
// second one here is ambiguous rather than additive - and enchantum prints the enumerator name,
// which is what a `format_as` returning the underlying value was a poor substitute for.

}   // namespace slook
