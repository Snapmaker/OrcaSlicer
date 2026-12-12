#include "HostAddress.hpp"

#include <algorithm>
#include <cctype>
#include <cstddef>

namespace Slic3r { namespace HostAddress {
namespace {

bool is_digit(char c) { return c >= '0' && c <= '9'; }
bool is_alpha(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }
bool is_hex(char c) { return is_digit(c) || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'); }

std::string trim(const std::string& s)
{
    const auto not_space = [](unsigned char c) { return !std::isspace(c); };
    auto       begin     = std::find_if(s.begin(), s.end(), not_space);
    auto       end       = std::find_if(s.rbegin(), s.rend(), not_space).base();
    return begin < end ? std::string(begin, end) : std::string();
}

bool is_ipv4(const std::string& s)
{
    int         parts = 0;
    std::size_t start = 0;
    while (true) {
        const std::size_t dot  = s.find('.', start);
        const std::string part = s.substr(start, dot == std::string::npos ? std::string::npos : dot - start);
        if (part.empty() || part.size() > 3 || !std::all_of(part.begin(), part.end(), is_digit) || std::stoi(part) > 255)
            return false;
        ++parts;
        if (dot == std::string::npos)
            break;
        start = dot + 1;
    }
    return parts == 4;
}

// Counts the 16-bit groups of one side of an IPv6 literal (the text before or
// after "::", or the whole literal). An IPv4 tail counts as two groups.
bool count_ipv6_groups(const std::string& part, bool allow_ipv4_tail, int& groups)
{
    groups = 0;
    if (part.empty())
        return true;
    std::size_t start = 0;
    while (true) {
        const std::size_t colon = part.find(':', start);
        const std::string group = part.substr(start, colon == std::string::npos ? std::string::npos : colon - start);
        if (colon == std::string::npos && allow_ipv4_tail && group.find('.') != std::string::npos) {
            if (!is_ipv4(group))
                return false;
            groups += 2;
            return true;
        }
        if (group.empty() || group.size() > 4 || !std::all_of(group.begin(), group.end(), is_hex))
            return false;
        ++groups;
        if (colon == std::string::npos)
            return true;
        start = colon + 1;
    }
}

bool is_ipv6_address(const std::string& s)
{
    if (s.empty())
        return false;
    const std::size_t double_colon = s.find("::");
    if (double_colon == std::string::npos) {
        int groups = 0;
        return count_ipv6_groups(s, true, groups) && groups == 8;
    }
    if (s.find("::", double_colon + 1) != std::string::npos)
        return false;
    int head = 0, tail = 0;
    return count_ipv6_groups(s.substr(0, double_colon), false, head) &&
           count_ipv6_groups(s.substr(double_colon + 2), true, tail) && head + tail <= 7;
}

bool is_zone_id(const std::string& zone)
{
    return !zone.empty() && std::all_of(zone.begin(), zone.end(), [](char c) {
        return is_alpha(c) || is_digit(c) || c == '-' || c == '.' || c == '_' || c == '~';
    });
}

// RFC 1123 host name, also allowing '_' (common in LAN names) and a trailing
// dot. The last label may not be all digits, so a malformed IPv4 literal such
// as "192.168.1.300" is rejected instead of being taken for a name.
bool is_host_name(const std::string& s)
{
    std::string name = s;
    if (!name.empty() && name.back() == '.')
        name.pop_back();
    if (name.empty() || name.size() > 253)
        return false;
    std::size_t start = 0;
    std::string label;
    while (true) {
        const std::size_t dot = name.find('.', start);
        label                 = name.substr(start, dot == std::string::npos ? std::string::npos : dot - start);
        if (label.empty() || label.size() > 63 || label.front() == '-' || label.back() == '-')
            return false;
        if (!std::all_of(label.begin(), label.end(), [](char c) { return is_alpha(c) || is_digit(c) || c == '-' || c == '_'; }))
            return false;
        if (dot == std::string::npos)
            break;
        start = dot + 1;
    }
    return !std::all_of(label.begin(), label.end(), is_digit);
}

bool is_scheme(const std::string& s)
{
    return !s.empty() && is_alpha(s.front()) && std::all_of(s.begin(), s.end(), [](char c) {
        return is_alpha(c) || is_digit(c) || c == '+' || c == '-' || c == '.';
    });
}

bool parse_port(const std::string& s, int& port)
{
    if (s.empty() || s.size() > 5 || !std::all_of(s.begin(), s.end(), is_digit))
        return false;
    const int value = std::stoi(s);
    if (value < 1 || value > 65535)
        return false;
    port = value;
    return true;
}

} // namespace

HostKind classify_host(const std::string& host)
{
    if (host.empty())
        return HostKind::Invalid;
    if (host.find(':') != std::string::npos) {
        const std::size_t percent = host.find('%');
        if (percent != std::string::npos && !is_zone_id(host.substr(percent + 1)))
            return HostKind::Invalid;
        return is_ipv6_address(host.substr(0, percent)) ? HostKind::IPv6 : HostKind::Invalid;
    }
    if (is_ipv4(host))
        return HostKind::IPv4;
    return is_host_name(host) ? HostKind::Name : HostKind::Invalid;
}

Endpoint parse(const std::string& address)
{
    Endpoint    result;
    std::string rest = trim(address);
    if (rest.empty())
        return result;

    std::string       scheme;
    const std::size_t scheme_end = rest.find("://");
    if (scheme_end != std::string::npos) {
        scheme = rest.substr(0, scheme_end);
        if (!is_scheme(scheme))
            return result;
        std::transform(scheme.begin(), scheme.end(), scheme.begin(), [](unsigned char c) { return char(std::tolower(c)); });
        rest = rest.substr(scheme_end + 3);
    }

    const std::size_t authority_end = rest.find_first_of("/?#");
    const std::string authority     = rest.substr(0, authority_end);
    const std::string path          = authority_end == std::string::npos ? std::string() : rest.substr(authority_end);
    if (authority.find('@') != std::string::npos)
        return result; // user info is not used for printer addresses

    std::string host;
    int         port = -1;
    if (!authority.empty() && authority.front() == '[') {
        const std::size_t close = authority.find(']');
        if (close == std::string::npos)
            return result;
        host                    = authority.substr(1, close - 1);
        const std::string after = authority.substr(close + 1);
        if (!after.empty() && (after.front() != ':' || !parse_port(after.substr(1), port)))
            return result;
        // RFC 6874 writes the zone separator as "%25" inside a URL.
        const std::size_t percent = host.find('%');
        if (percent != std::string::npos && host.compare(percent, 3, "%25") == 0 && host.size() > percent + 3)
            host.erase(percent + 1, 2);
        if (classify_host(host) != HostKind::IPv6)
            return result;
    } else {
        const std::size_t colon = authority.find(':');
        if (colon != std::string::npos && authority.find(':', colon + 1) != std::string::npos) {
            host = authority; // bare IPv6 literal; a port needs brackets
        } else if (colon != std::string::npos) {
            host = authority.substr(0, colon);
            if (!parse_port(authority.substr(colon + 1), port))
                return result;
        } else {
            host = authority;
        }
    }

    const HostKind kind = classify_host(host);
    if (kind == HostKind::Invalid)
        return result;
    result.scheme = std::move(scheme);
    result.host   = std::move(host);
    result.port   = port;
    result.path   = path;
    result.kind   = kind;
    return result;
}

std::string format_host(const std::string& host)
{
    if (host.find(':') != std::string::npos && (host.empty() || host.front() != '['))
        return "[" + host + "]";
    return host;
}

std::string format_authority(const std::string& host, int port)
{
    std::string out = format_host(host);
    if (port >= 0)
        out += ":" + std::to_string(port);
    return out;
}

std::string make_url(const std::string& scheme, const std::string& host, int port, const std::string& path)
{
    std::string url = scheme + "://" + format_authority(host, port);
    if (!path.empty()) {
        if (path.front() != '/')
            url += '/';
        url += path;
    }
    return url;
}

std::string with_port(const std::string& address, int port)
{
    if (port < 0)
        return address;
    const Endpoint ep = parse(address);
    if (ep.valid() && ep.scheme.empty() && ep.port < 0 && ep.path.empty())
        return format_authority(ep.host, port);
    return address + ":" + std::to_string(port);
}

}} // namespace Slic3r::HostAddress
