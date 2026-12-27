#pragma once
#include "slook_types.hpp"

#include <aglio/serializer.hpp>
#include <cstdint>
#include <optional>
#include <variant>

namespace slook {
namespace ServiceLookup {
    template<template<std::size_t> typename String>
    struct Request {
        String<maxNameSize> serviceName;
    };

    template<template<std::size_t> typename String, template<typename, std::size_t> typename Vector>
    struct Response {
        Service<String, Vector> service;
    };
}   // namespace ServiceLookup

template<template<std::size_t> typename String, template<typename, std::size_t> typename Vector>
using CommandSet
  = std::variant<ServiceLookup::Request<String>, ServiceLookup::Response<String, Vector>>;

// The count type of every string and vector in a datagram.
using SizeT = std::uint32_t;

// What slook's messages look like on the wire: aglio::shapeHashV<SizeT, CommandSet<...>>, pinned. It
// leaves type names and capacities out, so a firmware's static containers and a host's std ones hash
// alike; the pin is the check that they do - Lookup compiles only where its CommandSet hashes to this
// value, on every compiler, target and family. A change of a message (a member, a width, an order)
// or of an aglio encoding rule moves it: then this value changes with it, and the peers built before
// stop hearing each other (they drop each other's datagrams) instead of misreading them.
inline constexpr std::uint64_t shape = 0x27A7'9AB3'471E'440F;

// One slook UDP datagram: the datagram is its own length, so no count or frame goes around it.
//   "slook"      5 bytes, the identity: anything else on the port is not slook
//   shape        u64 little endian, the sender's shape (above); a datagram with another one is dropped
//   command      the variant index (one byte) and the Request or Response
template<template<std::size_t> typename String, template<typename, std::size_t> typename Vector>
struct Datagram {
    aglio::Constant<"slook">   magic{};
    std::uint64_t              shape{};
    CommandSet<String, Vector> command{};
};

}   // namespace slook
