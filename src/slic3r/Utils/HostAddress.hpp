#ifndef slic3r_HostAddress_hpp_
#define slic3r_HostAddress_hpp_

#include <string>

// Parsing and formatting of printer addresses typed by the user or stored in
// "print_host": IPv4 literals, IPv6 literals (bare or in brackets, with an
// optional zone ID) and DNS host names, each with an optional scheme, port and
// path. Pure string handling, no resolver and no platform headers, so it can be
// unit-tested on its own; name resolution is left to curl and Paho, which both
// resolve with getaddrinfo(AF_UNSPEC) and so reach either address family.
namespace Slic3r { namespace HostAddress {

enum class HostKind { Invalid, IPv4, IPv6, Name };

struct Endpoint
{
    std::string scheme; // lower case, without "://"; empty when none was given
    std::string host;   // without brackets; an IPv6 zone ID is kept as "%zone"
    int         port = -1; // -1 when no port was given
    std::string path;   // everything from the first '/', '?' or '#' after the host; may be empty
    HostKind    kind = HostKind::Invalid;

    bool valid() const { return kind != HostKind::Invalid; }
};

// Classifies a bare host (no brackets, no port). IPv6 may carry a "%zone".
HostKind classify_host(const std::string& host);

// Splits "[scheme://]host[:port][/path]". The host is "[v6]" with brackets, a
// bare IPv6 literal (which then cannot carry a port), an IPv4 literal or a DNS
// name. Returns an Endpoint whose kind is Invalid when the input is not one of
// these, so callers can fall back to their previous handling.
Endpoint parse(const std::string& address);

// Host as it must appear in a URL: IPv6 literals are bracketed. The zone ID is
// written as a raw "%zone" (not RFC 6874 "%25zone"): Paho hands the text inside
// the brackets to getaddrinfo unchanged, and curl accepts both forms.
std::string format_host(const std::string& host);

// "host" or "host:port" (port < 0 means no port), IPv6 bracketed.
std::string format_authority(const std::string& host, int port);

// "scheme://authority[path]"; a non-empty path that does not start with '/'
// gets one.
std::string make_url(const std::string& scheme, const std::string& host, int port, const std::string& path = {});

// Appends a port to an address typed without one: "1.2.3.4" + 4410 gives
// "1.2.3.4:4410" and "fe80::1" + 7125 gives "[fe80::1]:7125". With port < 0
// the address is returned unchanged. Addresses this helper does not understand
// fall back to address + ":" + port.
std::string with_port(const std::string& address, int port);

}} // namespace Slic3r::HostAddress

#endif // slic3r_HostAddress_hpp_
