#pragma once

// slook's Lookup over the standard library's containers, for a program on a PC.

#include "slook/slook.hpp"

#include <cstddef>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace slook {

template<typename T, std::size_t>
using StdVector = std::vector<T>;

template<std::size_t>
using StdString = std::string;

using StdService = Service<StdString, StdVector>;
using StdInfo    = Info<StdVector>;

using StdLookup
  = Lookup<StdVector,
           StdString,
           std::function<bool(std::optional<Endpoint> const&, std::span<std::byte const>)>,
           std::function<void(StdService const&, Endpoint const&)>>;

}   // namespace slook
