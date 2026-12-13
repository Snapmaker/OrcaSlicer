#include <catch2/catch_test_macros.hpp>

#include "slic3r/Utils/HostAddress.hpp"

using namespace Slic3r::HostAddress;

TEST_CASE("classify_host recognises IPv4 literals", "[HostAddress]")
{
    CHECK(classify_host("192.168.1.5") == HostKind::IPv4);
    CHECK(classify_host("0.0.0.0") == HostKind::IPv4);
    CHECK(classify_host("255.255.255.255") == HostKind::IPv4);
    CHECK(classify_host("192.168.1.256") == HostKind::Invalid);
    CHECK(classify_host("192.168.1.300") == HostKind::Invalid); // not taken for a name either
    CHECK(classify_host("192.168.1") == HostKind::Invalid);
    CHECK(classify_host("1.2.3.4.5") == HostKind::Invalid);
    CHECK(classify_host("1..2.3") == HostKind::Invalid);
}

TEST_CASE("classify_host recognises IPv6 literals", "[HostAddress]")
{
    CHECK(classify_host("::") == HostKind::IPv6);
    CHECK(classify_host("::1") == HostKind::IPv6);
    CHECK(classify_host("fe80::1") == HostKind::IPv6);
    CHECK(classify_host("2001:db8:0:0:0:0:0:1") == HostKind::IPv6);
    CHECK(classify_host("2001:DB8::abcd:1") == HostKind::IPv6);
    CHECK(classify_host("::ffff:192.0.2.10") == HostKind::IPv6);
    CHECK(classify_host("64:ff9b::192.0.2.33") == HostKind::IPv6);
    CHECK(classify_host("fe80::1%eth0") == HostKind::IPv6);
    CHECK(classify_host("fe80::1%12") == HostKind::IPv6);

    CHECK(classify_host(":::") == HostKind::Invalid);
    CHECK(classify_host("1::2::3") == HostKind::Invalid);
    CHECK(classify_host("2001:db8:0:0:0:0:0:0:1") == HostKind::Invalid); // nine groups
    CHECK(classify_host("2001:db8:0:0:0:0:1") == HostKind::Invalid);     // seven groups, no ::
    CHECK(classify_host("1:2:3:4:5:6:7::8") == HostKind::Invalid);       // :: with eight groups
    CHECK(classify_host("12345::1") == HostKind::Invalid);
    CHECK(classify_host("fe80::g") == HostKind::Invalid);
    CHECK(classify_host("fe80::1%") == HostKind::Invalid);
    CHECK(classify_host("fe80::1%eth 0") == HostKind::Invalid);
    CHECK(classify_host("::1.2.3.4:5") == HostKind::Invalid);
    CHECK(classify_host("[::1]") == HostKind::Invalid); // brackets belong to URLs, not hosts
}

TEST_CASE("classify_host recognises DNS names", "[HostAddress]")
{
    CHECK(classify_host("localhost") == HostKind::Name);
    CHECK(classify_host("u1") == HostKind::Name);
    CHECK(classify_host("u1.local") == HostKind::Name);
    CHECK(classify_host("printer-1.lan.example.net") == HostKind::Name);
    CHECK(classify_host("printer.example.net.") == HostKind::Name);
    CHECK(classify_host("my_printer.lan") == HostKind::Name);
    CHECK(classify_host("3dprinter.lan") == HostKind::Name);

    CHECK(classify_host("") == HostKind::Invalid);
    CHECK(classify_host("-printer.lan") == HostKind::Invalid);
    CHECK(classify_host("printer-.lan") == HostKind::Invalid);
    CHECK(classify_host("printer..lan") == HostKind::Invalid);
    CHECK(classify_host("prin ter") == HostKind::Invalid);
    CHECK(classify_host("printer/lan") == HostKind::Invalid);
    CHECK(classify_host(std::string(64, 'a') + ".lan") == HostKind::Invalid);
}

TEST_CASE("parse keeps IPv4 addresses as they were", "[HostAddress]")
{
    Endpoint ep = parse("192.168.1.5");
    CHECK(ep.kind == HostKind::IPv4);
    CHECK(ep.scheme.empty());
    CHECK(ep.host == "192.168.1.5");
    CHECK(ep.port == -1);
    CHECK(ep.path.empty());

    ep = parse("192.168.1.5:1884");
    CHECK(ep.kind == HostKind::IPv4);
    CHECK(ep.host == "192.168.1.5");
    CHECK(ep.port == 1884);

    ep = parse("http://192.168.1.5:7125/");
    CHECK(ep.scheme == "http");
    CHECK(ep.host == "192.168.1.5");
    CHECK(ep.port == 7125);
    CHECK(ep.path == "/");

    ep = parse("  192.168.1.5  ");
    CHECK(ep.host == "192.168.1.5");
}

TEST_CASE("parse accepts IPv6 literals with and without brackets", "[HostAddress]")
{
    Endpoint ep = parse("fe80::1");
    CHECK(ep.kind == HostKind::IPv6);
    CHECK(ep.host == "fe80::1");
    CHECK(ep.port == -1);

    ep = parse("[fe80::1]");
    CHECK(ep.kind == HostKind::IPv6);
    CHECK(ep.host == "fe80::1");
    CHECK(ep.port == -1);

    ep = parse("[2001:db8::7]:7125");
    CHECK(ep.kind == HostKind::IPv6);
    CHECK(ep.host == "2001:db8::7");
    CHECK(ep.port == 7125);

    ep = parse("HTTP://[2001:db8::7]:7125/server/info");
    CHECK(ep.scheme == "http");
    CHECK(ep.host == "2001:db8::7");
    CHECK(ep.port == 7125);
    CHECK(ep.path == "/server/info");

    // A bare literal cannot carry a port: the last group is part of the address.
    ep = parse("2001:db8::7:1884");
    CHECK(ep.host == "2001:db8::7:1884");
    CHECK(ep.port == -1);
}

TEST_CASE("parse accepts IPv6 zone IDs in raw and RFC 6874 form", "[HostAddress]")
{
    Endpoint ep = parse("fe80::1%eth0");
    CHECK(ep.kind == HostKind::IPv6);
    CHECK(ep.host == "fe80::1%eth0");

    ep = parse("[fe80::1%eth0]:1884");
    CHECK(ep.host == "fe80::1%eth0");
    CHECK(ep.port == 1884);

    ep = parse("http://[fe80::1%25eth0]:7125");
    CHECK(ep.host == "fe80::1%eth0");
    CHECK(ep.port == 7125);
}

TEST_CASE("parse accepts host names", "[HostAddress]")
{
    Endpoint ep = parse("u1.lan.example.net:7125");
    CHECK(ep.kind == HostKind::Name);
    CHECK(ep.host == "u1.lan.example.net");
    CHECK(ep.port == 7125);

    ep = parse("https://u1.local");
    CHECK(ep.scheme == "https");
    CHECK(ep.host == "u1.local");
    CHECK(ep.port == -1);
}

TEST_CASE("parse rejects what it does not understand", "[HostAddress]")
{
    CHECK_FALSE(parse("").valid());
    CHECK_FALSE(parse("   ").valid());
    CHECK_FALSE(parse("192.168.1.5:").valid());
    CHECK_FALSE(parse("192.168.1.5:0").valid());
    CHECK_FALSE(parse("192.168.1.5:65536").valid());
    CHECK_FALSE(parse("192.168.1.5:http").valid());
    CHECK_FALSE(parse("[fe80::1").valid());
    CHECK_FALSE(parse("[fe80::1]x").valid());
    CHECK_FALSE(parse("[192.168.1.5]:80").valid());
    CHECK_FALSE(parse("[u1.local]").valid());
    CHECK_FALSE(parse("user:pass@192.168.1.5").valid());
    CHECK_FALSE(parse("1http://u1.local").valid());
    CHECK_FALSE(parse("http://").valid());
}

TEST_CASE("format_host and format_authority bracket IPv6 only", "[HostAddress]")
{
    CHECK(format_host("192.168.1.5") == "192.168.1.5");
    CHECK(format_host("u1.local") == "u1.local");
    CHECK(format_host("fe80::1") == "[fe80::1]");
    CHECK(format_host("fe80::1%eth0") == "[fe80::1%eth0]");
    CHECK(format_host("[fe80::1]") == "[fe80::1]");

    CHECK(format_authority("192.168.1.5", -1) == "192.168.1.5");
    CHECK(format_authority("192.168.1.5", 8080) == "192.168.1.5:8080");
    CHECK(format_authority("u1.local", 7125) == "u1.local:7125");
    CHECK(format_authority("fe80::1", 7125) == "[fe80::1]:7125");
}

TEST_CASE("make_url builds URLs for every host kind", "[HostAddress]")
{
    CHECK(make_url("mqtt", "192.168.1.5", 1884) == "mqtt://192.168.1.5:1884");
    CHECK(make_url("mqtts", "u1.lan", 8883) == "mqtts://u1.lan:8883");
    CHECK(make_url("http", "fe80::1", 7125) == "http://[fe80::1]:7125");
    CHECK(make_url("mqtt", "fe80::1%eth0", 1884) == "mqtt://[fe80::1%eth0]:1884");
    CHECK(make_url("http", "192.168.1.5", -1, "server/info") == "http://192.168.1.5/server/info");
    CHECK(make_url("http", "192.168.1.5", -1, "/server/info") == "http://192.168.1.5/server/info");

    // Round trip through parse.
    const Endpoint ep = parse("[2001:db8::7]:7125");
    CHECK(make_url("http", ep.host, ep.port) == "http://[2001:db8::7]:7125");
}

TEST_CASE("with_port adds the port with a separator", "[HostAddress]")
{
    CHECK(with_port("192.168.1.5", -1) == "192.168.1.5");
    CHECK(with_port("192.168.1.5", 4410) == "192.168.1.5:4410");
    CHECK(with_port("u1.local", 4410) == "u1.local:4410");
    CHECK(with_port("fe80::1", 7125) == "[fe80::1]:7125");
    CHECK(with_port("[fe80::1]", 7125) == "[fe80::1]:7125");
    CHECK(with_port("fe80::1", -1) == "fe80::1");
    // Not understood: falls back to plain concatenation with a separator.
    CHECK(with_port("not a host", 80) == "not a host:80");
}
