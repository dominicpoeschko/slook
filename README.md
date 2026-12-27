# slook

Small service discovery over UDP multicast for modern C++ — a PC and a firmware find each
other **by name**, without a server and without a configured address.

Each side announces its services to a multicast group and answers who asks for them. The same
header-only core runs on a PC (over asio) and on a microcontroller (over the Kvasir network
stack, without heap or exceptions). Messages are serialized by
[aglio](https://github.com/dominicpoeschko/aglio).

```cpp
server->findServices("lamp.#", [](auto const& service, auto const& from) { /* found one */ });
```

## Features

- **Announce and find**: a service is a name, its addresses, a port and `tcp` or `udp`; a question
  is a name, or a prefix with `#` at the end.
- **Typed info**: a service can carry a struct of yours (a serial number, a build, more ports).
  Its shape is checked, so a peer with another version of the struct gets nothing instead of garbage.
- **Direct answers**: an answer goes only to who asked, an announcement to the whole group. One
  known peer can be asked by its address.
- **Two transports included**: `slook/boost_asio.hpp` (Boost.Asio or standalone asio) and
  `slook/kvasir_net.hpp`. For any other, `slook::Lookup` needs one function that sends a datagram.
- **Bounded on a firmware**: fixed-capacity containers, no allocation, and the largest datagram is
  checked at compile time.

## Requirements

- A **C++23** compiler
- [aglio](https://github.com/dominicpoeschko/aglio) (fetched automatically via CMake)
- For a PC program: Boost.Asio or standalone asio, brought by your project
- For a firmware: [kvasir_devices](https://github.com/kvasir-io/kvasir_devices) (`Kvasir::Net`) and
  the Kvasir SDK

## Installing

With CMake FetchContent — slook pulls in aglio itself, unless your project already has it:

```cmake
include(FetchContent)
FetchContent_Declare(
    slook
    GIT_REPOSITORY https://github.com/dominicpoeschko/slook.git
    GIT_TAG        v0.1.0)
FetchContent_MakeAvailable(slook)

target_link_libraries(my_app PRIVATE slook::slook)
```

A firmware links `slook::kvasir_net` instead.

## Usage

### On a PC: announce a service

`AsioServer` takes a log type, called with a `std::format` string and its values. It has to be
owned by a `std::shared_ptr`.

```cpp
#include <bit>
#include <format>
#include <iostream>
#include <memory>
#include <slook/boost_asio.hpp>

struct Log {
    template<typename... Ts>
    void operator()(std::format_string<Ts...> text, Ts&&... values) const {
        std::cerr << std::format(text, std::forward<Ts>(values)...) << '\n';
    }
};

int main() {
    slook::asio::io_context ioc;
    auto const server = std::make_shared<slook::AsioServer<Log>>(ioc, slook::defaultPort, slook::defaultGroup);
    server->start();

    slook::StdService service;
    service.name     = "lamp.kitchen";
    service.port     = 8080;
    service.protocol = slook::Protocol::tcp;
    for(auto const& address : slook::localIpv4Addresses()) {
        if(!address.is_loopback()) {
            service.addresses.push_back(std::bit_cast<slook::IPv4Address>(address.to_v4().to_bytes()));
        }
    }
    server->addService(service);
    ioc.run();
}
```

Without a fourth argument the system chooses the network interface; pass an interface's address to
choose it yourself, or use `MultiInterfaceAsioServer` to speak on all of them.

### On a PC: find services

```cpp
server->findServices("lamp.#", [](slook::StdService const& service, slook::Endpoint const&) {
    std::cout << service.name << " on port " << service.port << '\n';
});
```

- `"lamp.kitchen"` finds exactly this name, `"lamp.#"` everything that starts with `lamp.`, `"#"`
  everything.
- The callback runs for every matching answer *and* announcement, so the same service can come more
  than once. If several of your patterns match a service, the first one gets it.
- The `Endpoint` is where the datagram came from.
- UDP datagrams get lost. Call `findServices` with the same name again to ask again; the first
  callback stays.

To ask one known peer, name it as the third argument. This reaches a firmware; an `AsioServer`
listens to the group only.

```cpp
server->findServices("#", callback, slook::Endpoint{.address = address, .port = slook::defaultPort});
```

### Say more about a service

Any struct aglio can serialize, up to 192 bytes. Do not define it in an unnamed namespace: clang
refuses to reflect it there.

```cpp
struct LampInfo {
    std::uint32_t serial{};
    std::uint16_t statusPort{};
};

service.info = slook::infoOf<slook::StdVector>(LampInfo{.serial = 42, .statusPort = 80});

if(auto const info = slook::readInfo<LampInfo>(service.info)) {   // std::optional<LampInfo>
    std::cout << info->serial << '\n';
}
```

`readInfo` is empty if the service has no info or one of another shape. Name, addresses and port are
there in any case.

### On a firmware

```cpp
#include <slook/kvasir_net.hpp>

slook::KvasirNetServer<Stack, Clock> server{stack};   // room for 2 services and 1 search

// in the network loop
if(server.start()) {   // opens the socket and joins the group; cheap once it has
    server.announce("lamp.kitchen", 8080, slook::Protocol::tcp, LampInfo{.serial = 42});
    server.service();   // receives, answers, sends again what the link had no room for
}
```

- `announce` adds the stack's own addresses and only sends when something changed, so call it
  regularly: a new address from DHCP then goes out by itself.
- After a link loss call `stop()`; the next `start()` opens a new socket.
- `findServices` works as on the PC. Its callback can capture up to 16 bytes.

### Another transport

`slook::Lookup` is the protocol without a socket. Give it a function that sends (`to` is empty for
the group) and hand it what arrives:

```cpp
#include <slook/std_lookup.hpp>

slook::StdLookup lookup{[&](std::optional<slook::Endpoint> const& to, std::span<std::byte const> datagram) {
    return send(to, datagram);   // false: no room now, sendOwed() offers it again
}};

lookup.messageCallback(from, received);   // for every datagram
lookup.sendOwed();                        // in every pass of the loop
```

Return `true` for a datagram that can never be sent, as if it was lost on the way: with `false` it
would be offered forever.

## On the wire

| | |
|---|---|
| Group and port | `239.255.13.37`, UDP `7331` (`slook::defaultGroup`, `slook::defaultPort`) |
| Datagram | `slook`, the shape of the messages (8 bytes), then a question or an answer; at most 1024 bytes |
| Name | at most 128 characters |
| Addresses | at most 16 per service, IPv4 and IPv6 |

The limits for the name and the addresses hold on a firmware; a PC only has to stay below the size of
a datagram.

- **Versions**: if a release changes the messages, their shape changes, and peers with different shapes
  ignore each other. Then update both sides.
- **No security**: nothing is encrypted or authenticated. Anyone in the network can announce any name, so
  check who you are talking to on the connection itself.
- **Reach**: multicast stays in the local network. Some WiFi access points and switches filter it.

## Tests

```sh
cmake -S tests -B build && cmake --build build && ctest --test-dir build --output-on-failure
```

They check the bytes of a datagram, let a PC and a firmware hear each other, feed both with broken
input, and run the asio servers on the loopback interface. `just test-all` does it with clang and gcc.

## Releasing

Raise the version in `project(slook VERSION ...)` and push it to `master`. When the tests have passed, CI
waits for an approval of the job `release`, then creates the tag and the GitHub release.

## License

[MIT](LICENSE) © Dominic Poeschko
