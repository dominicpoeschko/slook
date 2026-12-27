#pragma once
#include "slook_commands.hpp"

#include <aglio/codec.hpp>
#include <aglio/shape.hpp>
#include <algorithm>
#include <concepts>
#include <cstddef>
#include <iterator>
#include <optional>
#include <span>
#include <string_view>
#include <type_traits>
#include <utility>

namespace slook {

// `value` as a service's info. Its longest encoding is known to fit: a struct of fixed size, or of
// ranges with a capacity.
template<template<typename,
                  std::size_t> typename Vector,
         typename T>
Info<Vector> infoOf(T const& value) {
    static_assert(aglio::maxSerializedSizeV<T, SizeT> <= maxInfoBytes,
                  "a service's info is at most slook::maxInfoBytes");
    Info<Vector> info{};
    // fits: checked above
    static_cast<void>(aglio::encode<SizeT>(info.bytes, value));
    info.shape = aglio::shapeHashV<SizeT, T>;
    return info;
}

// A service's info read as a T; nullopt: it is none (another struct, another version of it, nothing).
template<typename T,
         template<typename,
                  std::size_t> typename Vector>
std::optional<T> readInfo(Info<Vector> const& info) {
    T value{};
    if(info.shape != aglio::shapeHashV<SizeT, T>
       || !aglio::decode<SizeT>(std::span<std::byte const>{info.bytes}, value))
    {
        return std::nullopt;
    }
    return value;
}

// Whether a service called `name` is one that `query` asks for: that name, or, with a '#' at the end, every one that
// starts with what is in front of it.
constexpr bool nameMatches(std::string_view query,
                           std::string_view name) {
    if(query.ends_with('#')) {
        query.remove_suffix(1);
        return name.starts_with(query);
    }
    return name == query;
}

// slook's two halves: the services of this side, announced to the group and named to who asks for them, and the
// questions this side asks.
//
// `SendFunction`: bool(std::optional<Endpoint> const& to, std::span<std::byte const> datagram) - to the group where `to`
// is empty. False: the link has no room for it now, it is offered again (sendOwed()). One that can never go, to an asker
// the link has no way to, is taken like one lost on the wire: true.
// `ServiceCallback`: void(Service const&, Endpoint const& from), for each answer and announcement a question matches; it
// may come more than once.
template<template<typename, std::size_t> typename Vector,
         template<std::size_t> typename String,
         typename SendFunction,
         typename ServiceCallback,
         std::size_t MaxServices  = 2,
         std::size_t MaxCallbacks = 2>
struct Lookup {
    using Request    = slook::ServiceLookup::Request<String>;
    using Service    = slook::Service<String, Vector>;
    using Response   = slook::ServiceLookup::Response<String, Vector>;
    using CommandSet = slook::CommandSet<String, Vector>;
    using Datagram   = slook::Datagram<String, Vector>;

    static_assert(
      aglio::shapeHashV<SizeT,
                        CommandSet>
        == slook::shape,
      "slook's messages moved on the wire (or aglio's encoding did): restate slook::shape "
      "in slook_commands.hpp - every peer built before stops hearing this one");

    // With fixed-capacity containers the largest datagram is known here; std ones are checked per
    // datagram in fits().
    static constexpr bool fitsOneDatagram() {
        if constexpr(aglio::HasMaxSerializedSize<Datagram, SizeT>) {
            return aglio::maxSerializedSizeV<Datagram, SizeT> <= maxDatagramBytes;
        } else {
            return true;
        }
    }

    static_assert(fitsOneDatagram(),
                  "the largest slook datagram is over maxDatagramBytes");

    template<typename SendFunction_>
        requires(!std::same_as<std::remove_cvref_t<SendFunction_>,
                               Lookup>)
    Lookup(SendFunction_&& sendFunction_)
      : sendFunction{std::forward<SendFunction_>(sendFunction_)} {}

    // A datagram that came from `from`.
    void messageCallback(Endpoint const&            from,
                         std::span<std::byte const> data) {
        auto const question = read(from, data);
        if(!question) { return; }
        for(auto& entry : services) {
            if(nameMatches(*question, entry.service.name)) { answer(entry, from); }
        }
    }

    // False when the service table is full and this is a new name, or when its
    // announcement does not fit one datagram (a std::string name or address list
    // too long; never with the fixed-capacity containers) - the table is left as
    // it was then. False too when the link did not take the announcement: the
    // service is kept, answers a request, and is announced by the next call or by
    // sendOwed(). The table check is against max_size() rather than MaxServices
    // so it means the same thing for both instantiations: on the fixed-capacity
    // containers an embedded target uses it is a real bound, and on std::vector
    // it never trips.
    bool addService(Service const& newService) {
        auto it = std::find_if(services.begin(), services.end(), [&](auto const& entry) {
            return std::string_view{entry.service.name} == std::string_view{newService.name};
        });
        if(it == services.end() || !(it->service == newService)) {
            if(it == services.end() && services.size() >= services.max_size()) { return false; }
            // asked before the table changes: one that does not fit leaves the table as it was
            if(!fits(newService)) { return false; }
            if(it == services.end()) {
                services.push_back(Entry{newService});
                it = std::prev(services.end());
            } else {
                it->service   = newService;   // who waits for an answer still does
                it->announced = false;
            }
        }
        if(!it->announced) { announce(*it); }
        return it->announced;
    }

    // Offers what the link did not take again, an announcement or an answer, until it refuses one. For every pass of a
    // loop: with nothing owed it is the test of a flag.
    void sendOwed() {
        if(owed) { offerOwed(); }
    }

    // Asks for the services `name` matches (nameMatches()): the group, or the one peer at `to`. Who has one
    // answers to where the question came from.
    //
    // False when this is a new pattern and the callback table is full. The
    // request still goes out - answers to it are simply not delivered anywhere,
    // which is better than overrunning a fixed-capacity vector. False too, with
    // nothing registered or sent, when the request does not fit one datagram.
    template<typename Cb>
    bool findServices(std::string_view               name,
                      Cb&&                           cb,
                      std::optional<Endpoint> const& to = std::nullopt) {
        if(!fits(name)) { return false; }

        bool registered = true;
        if(serviceCallbacks.end()
           == std::find_if(serviceCallbacks.begin(),
                           serviceCallbacks.end(),
                           [&](auto const& scb) { return scb.first == name; }))
        {
            if(serviceCallbacks.size() < serviceCallbacks.max_size()) {
                serviceCallbacks.emplace_back(name, ServiceCallback{std::forward<Cb>(cb)});
            } else {
                registered = false;
            }
        }
        static_cast<void>(send(to, name));   // fits: checked above; who searches asks again
        return registered;
    }

private:
    struct Entry {
        Service service;
        // Its Response has gone to the group.
        bool announced{false};
        // Who asked for it and got no answer yet: the link had no room. One: of two that wait, the second asks again.
        std::optional<Endpoint> asker{};
    };

    SendFunction               sendFunction;
    Vector<Entry, MaxServices> services;
    // The link refused a Response since sendOwed() last went through the table.
    bool owed{false};

    Vector<std::pair<String<slook::maxNameSize>, ServiceCallback>, MaxCallbacks> serviceCallbacks;

    using Buffer = Vector<std::byte, maxDatagramBytes>;

    // The messages: a question is its name, an answer its service. A Datagram is the longest thing here beside its bytes
    // (a firmware's static containers hold their most), and a firmware's network loop has every path of slook under it:
    // each is made in one place, in a function that is not inlined and has returned before the next step - what is
    // read before it is answered, what is written before it is sent.
    static void fill(CommandSet&      command,
                     std::string_view question) {
        command.template emplace<Request>().serviceName = question;
    }

    static void fill(CommandSet&    command,
                     Service const& service) {
        command.template emplace<Response>().service = service;
    }

    template<typename T>
    [[gnu::noinline]] static bool write(Buffer&  out,
                                        T const& v) {
        Datagram datagram{.magic = {}, .shape = slook::shape, .command = {}};
        fill(datagram.command, v);
        return aglio::encode<SizeT>(out, datagram) && out.size() <= maxDatagramBytes;
    }

    // Whether v makes one datagram: always with the fixed-capacity containers, which is known here.
    template<typename T>
    static bool fits(T const& v) {
        if constexpr(aglio::HasMaxSerializedSize<Datagram, SizeT>) {
            return true;   // fitsOneDatagram() above
        } else {
            Buffer out;
            return write(out, v);
        }
    }

    // The question in a datagram; nullopt: there is none - an answer, which has gone to its callback, or no message of
    // ours: another identity, a short or long datagram, another shape.
    [[gnu::noinline]] std::optional<String<maxNameSize>> read(Endpoint const&            from,
                                                              std::span<std::byte const> data) {
        Datagram datagram;
        if(!aglio::decode<SizeT>(data, datagram) || datagram.shape != slook::shape) {
            return std::nullopt;
        }
        if(auto const* const request = std::get_if<Request>(&datagram.command)) {
            return request->serviceName;
        }
        if(auto const* const response = std::get_if<Response>(&datagram.command)) {
            hear(from, response->service);
        }
        return std::nullopt;
    }

    void hear(Endpoint const& from,
              Service const&  service) {
        auto const it
          = std::find_if(serviceCallbacks.begin(), serviceCallbacks.end(), [&](auto const& scb) {
                return nameMatches(scb.first, service.name);
            });
        if(it != serviceCallbacks.end()) { it->second(service, from); }
    }

    void announce(Entry& entry) {
        entry.announced = send(std::nullopt, entry.service);
        if(!entry.announced) { owed = true; }
    }

    void answer(Entry&          entry,
                Endpoint const& to) {
        if(send(to, entry.service)) { return; }
        if(!entry.asker) { entry.asker = to; }
        owed = true;
    }

    // Out of line: sendOwed() is in the caller's loop, this only where something is owed.
    [[gnu::noinline]] void offerOwed() {
        owed = false;
        for(auto& entry : services) {
            if(entry.asker) {
                auto const to = *entry.asker;
                entry.asker.reset();
                answer(entry, to);
            }
            if(!owed && !entry.announced) { announce(entry); }
            if(owed) { return; }
        }
    }

    // One datagram carrying v, sent: false when the link does not take it or it is over maxDatagramBytes. Out of
    // line on purpose: the datagram's buffer (maxDatagramBytes) lives in this frame only, on the way that sends.
    template<typename T>
    [[gnu::noinline]] bool send(std::optional<Endpoint> const& to,
                                T const&                       v) {
        Buffer out;
        return write(out, v) && sendFunction(to, out);
    }
};
}   // namespace slook
