// slook's datagram and Lookup on the host: the bytes on the wire (from the layout slook_commands.hpp
// states, not read back from the encoder), that a host speaker (std containers) and a firmware one
// (Kvasir's static containers) hear each other, and that anything but a whole datagram of this
// identity and shape is dropped.

#include <aglio/codec.hpp>
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <kvasir/Util/StaticFunction.hpp>
#include <kvasir/Util/StaticString.hpp>
#include <kvasir/Util/StaticVector.hpp>
#include <optional>
#include <slook/slook.hpp>
#include <slook/std_lookup.hpp>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// Not in the unnamed namespace: glaze looks their names up.
struct About {
    std::uint32_t           serial{};
    Kvasir::StaticString<8> build{};
    bool                    operator==(About const&) const = default;
};

struct OtherAbout {
    std::uint64_t           serial{};
    Kvasir::StaticString<8> build{};
};

namespace {

int failures = 0;

void check(bool             ok,
           std::string_view what) {
    if(!ok) {
        ++failures;
        std::fprintf(stderr, "FAIL: %.*s\n", static_cast<int>(what.size()), what.data());
    }
}

template<typename T, std::size_t N>
using FixVec = Kvasir::StaticVector<T, N>;
template<std::size_t N>
using FixStr = Kvasir::StaticString<N>;

using Bytes      = std::vector<std::byte>;
using HostLookup = slook::StdLookup;
using FixLookup  = slook::Lookup<
  FixVec,
  FixStr,
  Kvasir::StaticFunction<bool(std::optional<slook::Endpoint> const&, std::span<std::byte const>),
                         16>,
  Kvasir::StaticFunction<void(slook::Service<FixStr, FixVec> const&, slook::Endpoint const&), 16>,
  2,
  1>;

// Both families on the wire alike: no type name or capacity in the shape.
static_assert(aglio::shapeHashV<slook::SizeT,
                                slook::CommandSet<slook::StdString,
                                                  slook::StdVector>>
              == aglio::shapeHashV<slook::SizeT,
                                   slook::CommandSet<FixStr,
                                                     FixVec>>);
static_assert(aglio::maxSerializedSizeV<slook::Datagram<FixStr,
                                                        FixVec>,
                                        slook::SizeT>
              <= slook::maxDatagramBytes);

constexpr slook::Endpoint anyone{.address = slook::IPv4Address{}, .port = 40000};
constexpr slook::Endpoint other{.address = slook::IPv4Address{}, .port = 40001};

constexpr std::byte b(unsigned v) { return static_cast<std::byte>(v); }

// "slook", then the shape 0x27A79AB3471E440F little endian: the 13 bytes in front of every datagram.
constexpr std::array<std::byte, 13> header{b('s'),
                                           b('l'),
                                           b('o'),
                                           b('o'),
                                           b('k'),
                                           b(0x0F),
                                           b(0x44),
                                           b(0x1E),
                                           b(0x47),
                                           b(0xB3),
                                           b(0x9A),
                                           b(0xA7),
                                           b(0x27)};

Bytes withHeader(std::initializer_list<std::byte> command) {
    Bytes out{header.begin(), header.end()};
    out.insert(out.end(), command);
    return out;
}

// A Request for "ab": variant index 0, u32 count 2, the characters.
Bytes const requestAb = withHeader({b(0), b(2), b(0), b(0), b(0), b('a'), b('b')});

// A Response for "x" on 192.0.2.7, port 0x1234, udp: variant index 1; name count 1, 'x'; address count
// 1, IPAddress index 0 (IPv4), the array's count 4 (aglio writes a std::array's count too, and its
// reader insists on it), its four bytes; port u16; Protocol u32 (udp = 1); the info, none: its shape u64
// 0 and its count 0.
Bytes const responseX = withHeader(
  {b(1), b(1), b(0),   b(0), b(0), b('x'), b(1),    b(0),    b(0), b(0), b(0), b(4), b(0),
   b(0), b(0), b(192), b(0), b(2), b(7),   b(0x34), b(0x12), b(1), b(0), b(0), b(0), b(0),
   b(0), b(0), b(0),   b(0), b(0), b(0),   b(0),    b(0),    b(0), b(0), b(0)});

void goldenBytes() {
    std::vector<Bytes> sent;
    HostLookup         host{[&](auto const&, std::span<std::byte const> d) {
        sent.emplace_back(d.begin(), d.end());
        return true;
    }};

    check(host.findServices("ab", [](auto const&, auto const&) {}), "findServices packs");
    check(sent.size() == 1 && sent.back() == requestAb, "a Request's bytes");

    HostLookup::Service s;
    s.name = "x";
    s.addresses.emplace_back(slook::IPv4Address{b(192), b(0), b(2), b(7)});
    s.port     = 0x1234;
    s.protocol = slook::Protocol::udp;
    check(host.addService(s), "addService packs");
    check(sent.size() == 2 && sent.back() == responseX, "a Response's bytes");

    // the same bytes from the fixed family
    std::vector<Bytes> fixSent;
    FixLookup          fix{[&](auto const&, std::span<std::byte const> d) {
        fixSent.emplace_back(d.begin(), d.end());
        return true;
    }};
    FixLookup::Service fs;
    fs.name = "x";
    fs.addresses.push_back(slook::IPv4Address{b(192), b(0), b(2), b(7)});
    fs.port     = 0x1234;
    fs.protocol = slook::Protocol::udp;
    check(fix.addService(fs), "fixed addService packs");
    check(fixSent.size() == 1 && fixSent.back() == responseX, "the fixed family's Response bytes");
}

// What one Lookup hears of the bytes: the Responses its callback got.
int heard(Bytes const& datagram) {
    int        found = 0;
    HostLookup host{[](auto const&, std::span<std::byte const>) { return true; }};
    check(host.findServices("#", [&](auto const&, auto const&) { ++found; }), "findServices");
    host.messageCallback(anyone, datagram);
    return found;
}

void dropsWhatIsNotOurs() {
    check(heard(responseX) == 1, "a whole Response is heard");

    Bytes otherShape = responseX;
    otherShape[5] ^= b(1);
    check(heard(otherShape) == 0, "another shape is dropped");

    Bytes otherMagic = responseX;
    otherMagic[0]    = b('S');
    check(heard(otherMagic) == 0, "another identity is dropped");

    Bytes longer = responseX;
    longer.push_back(b(0));
    check(heard(longer) == 0, "a byte past the message is dropped");

    Bytes shorter = responseX;
    shorter.pop_back();
    check(heard(shorter) == 0, "a short datagram is dropped");

    // the framing slook had before its identity and shape: a u32 length in front of the command
    Bytes old{b(25), b(0), b(0), b(0)};
    old.insert(old.end(), responseX.begin() + header.size(), responseX.end());
    check(heard(old) == 0, "the old length-prefixed form is dropped");
}

void familiesHearEachOther() {
    std::vector<Bytes> toFix;
    std::vector<Bytes> toHost;
    HostLookup         host{[&](auto const&, std::span<std::byte const> d) {
        toFix.emplace_back(d.begin(), d.end());
        return true;
    }};
    FixLookup          fix{[&](auto const&, std::span<std::byte const> d) {
        toHost.emplace_back(d.begin(), d.end());
        return true;
    }};

    FixLookup::Service fs;
    fs.name = "probe.control";
    fs.addresses.push_back(slook::IPv6Address{b(0xFE), b(0x80)});
    fs.port     = 4242;
    fs.protocol = slook::Protocol::tcp;
    check(fix.addService(fs), "the fixed side announces");

    std::vector<HostLookup::Service> found;
    check(host.findServices("probe#",
                            [&](HostLookup::Service const& s, auto const&) { found.push_back(s); }),
          "the host side asks");
    for(auto const& d : toFix) {
        fix.messageCallback(anyone, d);
    }   // the request reaches the fixed side
    for(auto const& d : toHost) {
        host.messageCallback(anyone, d);
    }   // its announcement and its answer
    check(found.size() == 2, "the host heard the announcement and the answer");
    check(!found.empty() && found.front().name == "probe.control" && found.front().port == 4242
            && found.front().addresses.size() == 1
            && std::get<slook::IPv6Address>(found.front().addresses.front())[0] == b(0xFE),
          "the host read the fixed side's service");

    int fixFound = 0;
    check(fix.findServices("host.x",
                           [&](auto const& s, auto const&) { fixFound += s.port == 7 ? 1 : 0; }),
          "the fixed side asks");
    HostLookup::Service hs;
    hs.name     = "host.x";
    hs.port     = 7;
    hs.protocol = slook::Protocol::udp;
    toFix.clear();
    check(host.addService(hs), "the host announces");
    for(auto const& d : toFix) { fix.messageCallback(anyone, d); }
    check(fixFound == 1, "the fixed side read the host's service");
}

void tooLongIsRefused() {
    int        sends = 0;
    HostLookup host{[&](auto const&, std::span<std::byte const>) {
        ++sends;
        return true;
    }};

    HostLookup::Service s;
    s.name     = std::string(slook::maxDatagramBytes, 'n');
    s.port     = 1;
    s.protocol = slook::Protocol::tcp;
    check(!host.addService(s), "a service over one datagram is refused");
    check(sends == 0, "and nothing went out");

    // not kept either: a request for it finds nothing to answer with
    host.messageCallback(anyone, withHeader({b(0), b(1), b(0), b(0), b(0), b('#')}));
    check(sends == 0, "a refused service is not in the table");

    check(!host.findServices(std::string(slook::maxDatagramBytes, 'q'),
                             [](auto const&, auto const&) {}),
          "a request over one datagram is refused");
    check(sends == 0, "and nothing went out");

    s.name = "fits";
    check(host.addService(s), "a short one goes out");
    check(sends == 1, "one datagram");
    check(host.addService(s), "the same one again");
    check(sends == 1, "not sent twice");
}

void changedServiceReplaces() {
    std::vector<Bytes>  sent;
    HostLookup          host{[&](auto const&, std::span<std::byte const> d) {
        sent.emplace_back(d.begin(), d.end());
        return true;
    }};
    HostLookup::Service s;
    s.name     = "svc";
    s.port     = 1;
    s.protocol = slook::Protocol::tcp;
    check(host.addService(s), "announced");
    s.port = 2;
    check(host.addService(s), "announced again, changed");
    check(sent.size() == 2, "a change goes out");

    sent.clear();
    host.messageCallback(anyone, withHeader({b(0), b(1), b(0), b(0), b(0), b('#')}));
    std::vector<int> ports;
    HostLookup       listener{[](auto const&, std::span<std::byte const>) { return true; }};
    check(listener.findServices(
            "#",
            [&](HostLookup::Service const& got, auto const&) { ports.push_back(got.port); }),
          "listener asks");
    for(auto const& d : sent) { listener.messageCallback(anyone, d); }
    check(ports == std::vector<int>{2}, "the table holds the changed service, once");
}

Bytes const requestAll = withHeader({b(0), b(1), b(0), b(0), b(0), b('#')});

// Two services on a link that has room for `room` more datagrams.
struct BusyLink {
    int              room{0};
    int              offered{0};
    std::vector<int> ports{};   // of the Responses it took
    std::vector<std::optional<slook::Endpoint>>
               to{};   // and where each went: nowhere named, the group
    HostLookup peer{[](auto const&, std::span<std::byte const>) { return true; }};
    HostLookup ours{[this](auto const& where, std::span<std::byte const> d) {
        ++offered;
        if(room == 0) { return false; }
        --room;
        to.push_back(where);
        peer.messageCallback(anyone, d);
        return true;
    }};

    BusyLink() {
        check(peer.findServices(
                "#",
                [this](HostLookup::Service const& s, auto const&) { ports.push_back(s.port); }),
              "the peer listens");
    }

    BusyLink(BusyLink const&)            = delete;
    BusyLink& operator=(BusyLink const&) = delete;

    bool add(std::string_view name,
             std::uint16_t    port) {
        HostLookup::Service s;
        s.name     = name;
        s.port     = port;
        s.protocol = slook::Protocol::tcp;
        return ours.addService(s);
    }
};

// An announcement the link has no room for is not lost: it goes out later, once.
void refusedAnnouncementIsOwed() {
    BusyLink link;
    check(!link.add("one", 1), "an announcement refused is not announced");
    link.ours.sendOwed();
    check(link.ports.empty() && link.offered == 2, "offered again, refused again");
    link.room = 5;
    link.ours.sendOwed();
    check(link.ports == std::vector<int>{1}, "it goes out when there is room");
    link.ours.sendOwed();
    check(link.add("one", 1), "announced now");
    check(link.ports == std::vector<int>{1} && link.offered == 3, "and not sent twice");

    link.room = 0;
    check(!link.add("one", 2), "the changed one is refused");
    link.room = 1;
    check(link.add("one", 2), "the same call again announces it");
    check(link.ports == std::vector<int>{1, 2}, "with what changed");
}

using Went = std::vector<std::optional<slook::Endpoint>>;

// What is not announced yet answers a request, with what it is now: an answer goes to who asked, and is no
// announcement.
void unannouncedServiceAnswers() {
    BusyLink link;
    check(!link.add("one", 1), "refused");
    check(!link.add("one", 2), "changed, refused");
    link.room = 5;
    link.ours.messageCallback(anyone, requestAll);
    check(link.ports == std::vector<int>{2} && link.to == Went{anyone},
          "a request is answered with the service as it is, to who asked");
    link.ours.sendOwed();
    check(link.ports == std::vector<int>{2, 2} && link.to == Went{anyone, std::nullopt},
          "the group is still told");
    link.ours.sendOwed();
    check(link.ports.size() == 2, "once");
}

// One question, two answers, room for one: the other goes out later, to who asked.
void refusedAnswerIsOwed() {
    BusyLink link;
    link.room = 2;
    check(link.add("one", 1) && link.add("two", 2), "both announced");
    check(link.to == Went{std::nullopt, std::nullopt}, "to the group");
    link.ports.clear();
    link.to.clear();
    link.room = 1;
    link.ours.messageCallback(anyone, requestAll);
    check(link.ports == std::vector<int>{1}, "the first answer goes out");
    link.offered = 0;
    link.ours.sendOwed();
    check(link.offered == 1, "one is owed");
    link.room = 5;
    link.ours.sendOwed();
    check(link.ports == std::vector<int>{1, 2} && link.to == Went{anyone, anyone},
          "the second when there is room, the first not again");
}

// Two ask while the link has no room: the first is remembered, the second asks again.
void oneAskerIsRemembered() {
    BusyLink link;
    link.room = 1;
    check(link.add("one", 1), "announced");
    link.to.clear();
    link.ours.messageCallback(anyone, requestAll);
    link.ours.messageCallback(other, requestAll);
    check(link.to.empty(), "no room for either");
    link.room = 5;
    link.ours.sendOwed();
    link.ours.sendOwed();
    check(link.to == Went{anyone}, "the first gets its answer, once");
    link.ours.messageCallback(other, requestAll);
    check(link.to == Went{anyone, other}, "the second when it asks again");
}

// What a service says changes while an answer of it is owed: the asker still gets one, the new one.
void anAskerOutlivesAChange() {
    BusyLink link;
    link.room = 1;
    check(link.add("one", 1), "announced");
    link.to.clear();
    link.ports.clear();
    link.ours.messageCallback(anyone, requestAll);
    check(!link.add("one", 2), "changed, no room to tell it");
    link.room = 5;
    link.ours.sendOwed();
    check(link.to == Went{anyone, std::nullopt} && link.ports == std::vector<int>{2, 2},
          "the asker and the group, both with the new one");
}

// An owed answer and an owed announcement of one service, room for one at a time: the asker first.
void askerBeforeAnnouncement() {
    BusyLink link;
    check(!link.add("one", 1), "refused");
    link.ours.messageCallback(anyone, requestAll);
    link.offered = 0;
    link.ours.sendOwed();
    check(link.offered == 1, "a pass ends with the first the link refuses");
    for(int pass = 0; pass != 3; ++pass) {
        link.room = 1;
        link.ours.sendOwed();
    }
    check(link.to == Went{anyone, std::nullopt}, "each once, the asker first");
}

// With several owed a pass asks a link without room once.
void owedAsksOnceAPass() {
    BusyLink link;
    check(!link.add("one", 1) && !link.add("two", 2), "both refused");
    link.offered = 0;
    link.ours.sendOwed();
    check(link.offered == 1, "one try a pass");
    link.room = 1;
    link.ours.sendOwed();
    link.room = 1;
    link.ours.sendOwed();
    check(link.ports == std::vector<int>{1, 2}, "each goes out once");
}

// Where a question goes, and who the answer is said to be from.
void oneCanBeAsked() {
    std::vector<std::optional<slook::Endpoint>> to;
    std::vector<slook::Endpoint>                from;
    HostLookup host{[&](auto const& where, std::span<std::byte const>) {
        to.push_back(where);
        return true;
    }};
    auto const hear = [&](auto const&, slook::Endpoint const& who) { from.push_back(who); };
    check(host.findServices("#", hear) && host.findServices("#", hear, other), "asks both ways");
    check(to == Went{std::nullopt, other}, "the group, then the one named");
    host.messageCallback(other, responseX);
    check(from == std::vector{other}, "one callback, and who answered");
}

void names() {
    using slook::nameMatches;
    static_assert(nameMatches("ab", "ab") && !nameMatches("ab", "abc")
                  && !nameMatches("ab", "xab"));
    static_assert(nameMatches("ab#", "ab") && nameMatches("ab#", "abc")
                  && !nameMatches("ab#", "xab"));
    static_assert(nameMatches("#", "") && nameMatches("#", "ab"));
    static_assert(!nameMatches("a#b", "ab") && !nameMatches("#ab", "xab"));
    static_assert(nameMatches("", "") && !nameMatches("", "a"));
}

// What a service says of itself: from a firmware to a host, there and back; another struct is not read as it.
void infoTravels() {
    std::vector<Bytes> sent;
    FixLookup          fix{[&](auto const&, std::span<std::byte const> d) {
        sent.emplace_back(d.begin(), d.end());
        return true;
    }};
    About              about{.serial = 0x0403'0201};
    about.build = "v1";
    FixLookup::Service fs;
    fs.name     = "x";
    fs.port     = 1;
    fs.protocol = slook::Protocol::tcp;
    fs.info     = slook::infoOf<FixVec>(about);
    check(fix.addService(fs) && sent.size() == 1, "announced");
    // its aglio bytes: the number, the count of the text, the text
    Bytes const tail{b(1), b(2), b(3), b(4), b(2), b(0), b(0), b(0), b('v'), b('1')};
    check(sent.back().size() > tail.size()
            && std::equal(tail.rbegin(), tail.rend(), sent.back().rbegin()),
          "the info's bytes end the datagram");

    std::vector<HostLookup::Service> got;
    HostLookup host{[](auto const&, std::span<std::byte const>) { return true; }};
    check(
      host.findServices("#", [&](HostLookup::Service const& s, auto const&) { got.push_back(s); }),
      "asked");
    host.messageCallback(anyone, sent.back());
    check(got.size() == 1 && slook::readInfo<About>(got.back().info) == about, "there and back");
    check(got.size() == 1 && !slook::readInfo<OtherAbout>(got.back().info) && got.back().name == "x"
            && got.back().port == 1,
          "another struct: not read, the service is still known");
    check(!slook::readInfo<About>(slook::StdInfo{}), "no info: nothing read");
    if(got.size() == 1) {
        auto renamed = got.back().info;
        ++renamed.shape;
        check(!slook::readInfo<About>(renamed),
              "bytes that fit, said to be another struct: not read");
    }
    if(got.size() == 1) {
        auto cut = got.back().info;
        cut.bytes.pop_back();
        check(!slook::readInfo<About>(cut), "cut short: nothing read");
    }

    about.build = "v2";
    fs.info     = slook::infoOf<FixVec>(about);
    check(fix.addService(fs) && sent.size() == 2, "a changed info is announced");
    check(fix.addService(fs) && sent.size() == 2, "the same one is not");
}

}   // namespace

int main() {
    names();
    oneCanBeAsked();
    infoTravels();
    oneAskerIsRemembered();
    anAskerOutlivesAChange();
    askerBeforeAnnouncement();
    goldenBytes();
    dropsWhatIsNotOurs();
    familiesHearEachOther();
    tooLongIsRefused();
    changedServiceReplaces();
    refusedAnnouncementIsOwed();
    unannouncedServiceAnswers();
    refusedAnswerIsOwed();
    owedAsksOnceAPass();
    if(failures != 0) {
        std::fprintf(stderr, "%d failure(s)\n", failures);
        return 1;
    }
    std::puts("slook_test: ok");
    return 0;
}
