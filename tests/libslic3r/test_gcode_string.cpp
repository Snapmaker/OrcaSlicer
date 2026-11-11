#include <catch2/catch_test_macros.hpp>

#include "libslic3r/GCode/GCodeString.hpp"
#include "libslic3r/GCodeReader.hpp"

#include <atomic>
#include <cstring>
#include <random>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

using namespace Slic3r;

namespace {

constexpr size_t BLOCK = GCodeString::BLOCK_SIZE;

std::string random_line(std::mt19937& rng, size_t len)
{
    static const char*  alpha     = "0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ ;:=.-+*/";
    static const size_t alpha_len = std::strlen(alpha);
    std::string         s;
    s.reserve(len);
    if (len >= 4096) {
        // Huge (block-boundary / jumbo) lines: cheap deterministic fill.
        for (size_t i = 0; i < len; ++i)
            s.push_back(alpha[(i * 131 + 7) % alpha_len]);
        return s;
    }
    std::uniform_int_distribution<size_t> pick(0, alpha_len - 1);
    for (size_t i = 0; i < len; ++i)
        s.push_back(alpha[pick(rng)]);
    return s;
}

// Collects blocks as (begin, end) pointer ranges, skipping empty blocks.
std::vector<std::pair<const char*, const char*>> block_ranges(const GCodeString& gs)
{
    std::vector<std::pair<const char*, const char*>> out;
    gs.for_each_block([&](const char* data, size_t len) { out.emplace_back(data, data + len); });
    return out;
}

// Every non-tail block ends on a line boundary, including blocks that grew
// while completing a partial line.
void check_block_invariants(const GCodeString& gs)
{
    auto ranges = block_ranges(gs);
    for (size_t i = 0; i + 1 < ranges.size(); ++i) {
        REQUIRE(ranges[i].second[-1] == '\n');
    }
}

// Walks gs with LineCursor and returns the lines joined back with '\n'
// (mirrors getline semantics, including a final line without '\n').
std::string cursor_joined_lines(const GCodeString& gs)
{
    std::string             joined;
    GCodeString::LineCursor cur(gs);
    std::string_view        line;
    size_t                  gstart = 0, glen = 0;
    while (cur.next(line, gstart, glen)) {
        if (!joined.empty())
            joined.push_back('\n');
        joined.append(line);
    }
    return joined;
}

// getline-based reference for cursor_joined_lines.
std::string reference_joined_lines(const std::string& ref)
{
    std::istringstream iss(ref);
    std::string        line, joined;
    while (std::getline(iss, line)) {
        if (!joined.empty())
            joined.push_back('\n');
        joined += line;
    }
    return joined;
}

std::vector<std::string> reference_lines(const std::string& ref)
{
    std::vector<std::string> lines;
    std::istringstream       iss(ref);
    std::string              line;
    while (std::getline(iss, line))
        lines.push_back(line);
    return lines;
}

} // namespace

TEST_CASE("GCodeString packs short moved snippets into the tail", "[GCodeString]")
{
    GCodeString out;
    std::string expected;
    for (size_t i = 0; i < 2000; ++i) {
        GCodeString part("G1 X1 Y2 E3\n");
        out.append(std::move(part));
        REQUIRE(part.empty());
        expected += "G1 X1 Y2 E3\n";
    }
    REQUIRE(out.equals(expected));
    REQUIRE(block_ranges(out).size() == 1);
}

TEST_CASE("GCodeString transfers large blocks without copying bytes", "[GCodeString]")
{
    GCodeString out("prefix\n");
    GCodeString part;
    part.append(std::string(BLOCK - 1, 'X'));
    part.append('\n');
    const auto before = block_ranges(part);
    out.append(std::move(part));
    const auto after = block_ranges(out);
    REQUIRE(part.empty());
    REQUIRE(after.size() == 2);
    REQUIRE(after.back() == before.front());
    REQUIRE(out.size() == BLOCK + 7);
}

TEST_CASE("GCodeString packs medium fragments instead of retaining sparse blocks", "[GCodeString]")
{
    const std::string fragment = std::string(8191, 'x') + '\n';
    GCodeString       output;
    std::string       expected;
    for (size_t i = 0; i < 100; ++i) {
        GCodeString part(fragment);
        output.append(std::move(part));
        expected += fragment;
        REQUIRE(part.empty());
    }
    REQUIRE(output.equals(expected));
    REQUIRE(block_ranges(output).size() == 2);
    STATIC_REQUIRE(noexcept(output.clear()));
}

TEST_CASE("GCodeString accepts long custom lines arriving in small pieces", "[GCodeString]")
{
    GCodeString       out("prefix\n");
    const std::string piece(1024, 'X');
    for (size_t i = 0; i < 2048; ++i)
        out.append(piece);
    out.append("\nnext\n");
    REQUIRE(out.equals("prefix\n" + std::string(2048 * piece.size(), 'X') + "\nnext\n"));
    check_block_invariants(out);
    REQUIRE(cursor_joined_lines(out) == reference_joined_lines(out.to_string()));
}

TEST_CASE("GCodeReader parses bounded views and literals", "[GCodeString][GCodeReader]")
{
    GCodeReader reader;
    size_t      lines = 0;
    reader.parse_buffer(std::string_view{}, [&](GCodeReader&, const GCodeReader::GCodeLine&) { ++lines; });
    REQUIRE(lines == 0);
    reader.parse_buffer("G90");
    const char text[] = {'G', '1', ' ', 'X', '1', '.', '5', ' ', 'Y', '2', '9'};
    // The view ends at Y2. The following byte belongs to unrelated storage.
    reader.parse_buffer(std::string_view(text, sizeof(text) - 1), [&](GCodeReader&, const GCodeReader::GCodeLine& line) {
        ++lines;
        REQUIRE(line.raw() == "G1 X1.5 Y2");
        REQUIRE(line.x() == 1.5f);
        REQUIRE(line.y() == 2.f);
    });
    REQUIRE(lines == 1);
}

TEST_CASE("GCodeString line-splitting fuzz keeps invariants", "[GCodeString]")
{
    std::mt19937 rng(12345);
    // Line lengths around 1 / power-of-two boundaries / block boundaries.
    const size_t fixed_lens[] = {1, 2, 63, 64, 255, 256, BLOCK - 1, BLOCK - 2, BLOCK, BLOCK + 2};

    GCodeString gs;
    std::string ref;
    // Phase 1: short-to-medium random lines, so several sealed 512K blocks
    // accumulate before the boundary lengths hit.
    for (int i = 0; i < 3000; ++i) {
        std::string line = random_line(rng, 1 + rng() % 1000);
        gs.append(line.data(), line.size());
        gs.append('\n');
        ref.append(line);
        ref.push_back('\n');
    }
    // Phase 2: one line of each boundary length, separated by random lines.
    for (size_t len : fixed_lens) {
        std::string line = random_line(rng, len);
        gs.append(line.data(), line.size());
        gs.append('\n');
        ref.append(line);
        ref.push_back('\n');
        std::string sep = random_line(rng, 1 + rng() % 1000);
        gs.append(sep);
        gs.append('\n');
        ref.append(sep);
        ref.push_back('\n');
    }

    REQUIRE(gs.size() == ref.size());
    REQUIRE(gs.to_string() == ref);
    REQUIRE(gs.equals(ref));
    check_block_invariants(gs);

    // Lines produced by LineCursor match the reference line sequence and each
    // view lies inside a single block.
    auto                    ranges = block_ranges(gs);
    GCodeString::LineCursor cur(gs);
    std::string_view        line;
    size_t                  gstart = 0, glen = 0, walked = 0;
    auto                    ref_lines = reference_lines(ref);
    size_t                  li        = 0;
    while (cur.next(line, gstart, glen)) {
        REQUIRE(gstart == walked);
        REQUIRE(li < ref_lines.size());
        REQUIRE(line == ref_lines[li]);
        REQUIRE(glen == line.size() + 1); // every fuzz line is '\n'-terminated
        bool inside_one_block = false;
        for (auto& r : ranges)
            if (line.data() >= r.first && line.data() + line.size() <= r.second)
                inside_one_block = true;
        REQUIRE(inside_one_block);
        walked += glen;
        ++li;
    }
    REQUIRE(walked == ref.size());
    REQUIRE(cursor_joined_lines(gs) == reference_joined_lines(ref));
}

TEST_CASE("GCodeString at / view_at", "[GCodeString]")
{
    std::mt19937 rng(777);
    GCodeString  gs;
    std::string  ref;
    for (int i = 0; i < 2500; ++i) {
        std::string line = "line " + std::to_string(i) + " " + random_line(rng, 460);
        gs.append(line);
        gs.append('\n');
        ref += line;
        ref += '\n';
    }
    REQUIRE(gs.size() > 2 * BLOCK);

    for (size_t i = 0; i < ref.size(); ++i)
        REQUIRE(gs.at(i) == ref[i]);

    // Dense sampling around every block boundary (offset -1, 0, +1).
    size_t prefix = 0;
    for (auto& r : block_ranges(gs)) {
        const size_t len = size_t(r.second - r.first);
        if (prefix > 0)
            REQUIRE(gs.at(prefix - 1) == ref[prefix - 1]);
        if (prefix + 1 < ref.size())
            REQUIRE(gs.at(prefix + 1) == ref[prefix + 1]);
        REQUIRE(gs.view_at(prefix, 1) == std::string_view(ref.data() + prefix, 1));
        (void) len;
        prefix += len;
    }

    // Legal single-block views compare against the reference substring.
    std::uniform_int_distribution<size_t> pick(0, ref.size() / 2);
    for (int i = 0; i < 200; ++i) {
        const size_t idx = pick(rng);
        // keep the view inside the block containing idx
        size_t bstart = 0, bend = 0;
        for (auto& r : block_ranges(gs)) {
            bend = size_t(r.second - r.first) + bstart;
            if (idx >= bstart && idx < bend)
                break;
            bstart = bend;
        }
        const size_t     max_len = bend - idx;
        const size_t     len     = 1 + rng() % max_len;
        std::string_view v       = gs.view_at(idx, len);
        REQUIRE(v == std::string_view(ref.data() + idx, len));
    }
    REQUIRE(gs.view_at(0, 0).empty());
}

TEST_CASE("GCodeString large and exact-fill appends", "[GCodeString]")
{
    // Single 3 MB append with many internal lines.
    std::string unit(64, 'X');
    unit[63] = '\n';
    std::string ref;
    ref.reserve(3 * 1024 * 1024);
    while (ref.size() < 3 * 1024 * 1024)
        ref += unit;

    GCodeString a;
    a.append(ref.data(), ref.size());
    REQUIRE(a.size() == ref.size());
    REQUIRE(a.to_string() == ref);
    check_block_invariants(a);

    // A segment that exactly fills the open tail block mid-line: the tail
    // stays open and the line is completed by growing the block (jumbo path).
    GCodeString b;
    std::string fill(BLOCK, 'A');
    fill[100] = '\n';
    b.append(fill.data(), fill.size());
    b.append("rest of the line\n");
    REQUIRE(b.to_string() == fill + "rest of the line\n");
    check_block_invariants(b);

    // A segment that exactly fills the tail block ending with '\n': the block
    // seals, the next line starts a fresh block.
    GCodeString c;
    std::string fill2(BLOCK, 'B');
    fill2[BLOCK - 1] = '\n';
    c.append(fill2.data(), fill2.size());
    c.append("next\n");
    REQUIRE(c.to_string() == fill2 + "next\n");
    check_block_invariants(c);

    // Appends without any '\n' accumulate into one open mid-line tail.
    GCodeString d;
    d.append("abc").append("def").append(std::string_view("ghi"));
    d += '\n';
    REQUIRE(d.to_string() == "abcdefghi\n");
    REQUIRE(d.equals("abcdefghi\n"));
}

TEST_CASE("GCodeString block-stealing append", "[GCodeString]")
{
    std::mt19937 rng(42);

    GCodeString a, b;
    std::string refa, refb;
    for (int i = 0; i < 400; ++i) {
        std::string la = "a" + random_line(rng, 300) + "\n";
        std::string lb = "b" + random_line(rng, 300) + "\n";
        a.append(la);
        b.append(lb);
        refa += la;
        refb += lb;
    }
    a.append(std::move(b));
    REQUIRE(a.to_string() == refa + refb);
    REQUIRE(b.empty());
    REQUIRE(b.size() == 0);
    check_block_invariants(a);

    // Fallback path: target tail holds a partial line, source blocks must be
    // copied, not spliced.
    GCodeString e, f;
    e.append("partial line without newline");
    f.append("X1 Y1\nX2 Y2\n");
    e.append(std::move(f));
    REQUIRE(e.to_string() == "partial line without newlineX1 Y1\nX2 Y2\n");
    REQUIRE(f.empty());

    // Stealing into an empty target moves the whole chain.
    GCodeString g;
    g.append("moved\nwhole\n");
    GCodeString h;
    h.append(std::move(g));
    REQUIRE(h.to_string() == "moved\nwhole\n");
    REQUIRE(g.empty());

    // Source with an open tail (no trailing '\n') legally becomes the target
    // tail; a jumbo source line survives the steal.
    GCodeString j, k;
    j.append("first\n");
    std::string jumbo(GCodeString::BLOCK_SIZE + 64 * 1024 - 8, 'J');
    k.append(jumbo);
    k.append('\n');
    k.append("after jumbo, open tail");
    j.append(std::move(k));
    REQUIRE(j.size() == std::string("first\n").size() + jumbo.size() + 1 + std::strlen("after jumbo, open tail"));
    REQUIRE(j.to_string() == "first\n" + jumbo + "\nafter jumbo, open tail");
    REQUIRE(k.empty());
    // The jumbo line is delivered as one line by the cursor.
    std::string_view        line;
    size_t                  gstart = 0, glen = 0;
    GCodeString::LineCursor cur(j);
    REQUIRE(cur.next(line, gstart, glen));
    REQUIRE(line == "first");
    REQUIRE(cur.next(line, gstart, glen));
    REQUIRE(line.size() == jumbo.size());
    REQUIRE(std::memcmp(line.data(), jumbo.data(), jumbo.size()) == 0);
    REQUIRE(cur.next(line, gstart, glen));
    REQUIRE(line == "after jumbo, open tail");
    REQUIRE(!cur.next(line, gstart, glen));
}

TEST_CASE("GCodeString rewind_to", "[GCodeString]")
{
    std::mt19937        rng(99);
    GCodeString         gs;
    std::string         ref;
    std::vector<size_t> line_starts;
    for (int i = 0; i < 3000; ++i) {
        std::string line = random_line(rng, 500) + "\n";
        line_starts.push_back(ref.size());
        gs.append(line);
        ref += line;
    }
    REQUIRE(gs.size() > 2 * BLOCK);

    // Global offsets of block boundaries for boundary rewinds.
    std::vector<size_t> bounds;
    size_t              prefix = 0;
    for (auto& r : block_ranges(gs)) {
        prefix += size_t(r.second - r.first);
        bounds.push_back(prefix);
    }
    REQUIRE(bounds.size() >= 3);

    auto do_rewind = [&](size_t target) {
        GCodeString local;
        std::string lref;
        for (int i = 0; i < 3000; ++i) {
            std::string line = random_line(rng, 500) + "\n";
            local.append(line);
            lref += line;
        }
        local.rewind_to(target);
        REQUIRE(local.size() == target);
        REQUIRE(local.to_string() == lref.substr(0, target));
        REQUIRE(local.equals(lref.substr(0, target)));
        check_block_invariants(local);
        // Appends continue correctly after the rewind.
        local.append("tail-after-rewind\n");
        REQUIRE(local.to_string() == lref.substr(0, target) + "tail-after-rewind\n");
        // Line iteration sees exactly the kept prefix.
        std::string kept = lref.substr(0, target) + "tail-after-rewind\n";
        REQUIRE(cursor_joined_lines(local) == reference_joined_lines(kept));
    };

    // Rewind exactly onto a block boundary (a line boundary here as well).
    do_rewind(bounds[0]);
    // Rewind into the middle of a block, exactly onto a line start.
    do_rewind(line_starts[1500]);
    // Rewind into the middle of a line: legal, continues on append.
    do_rewind(line_starts[1500] + 17);

    // rewind_to(0) empties the string.
    GCodeString z;
    z.append("abc\ndef\n");
    z.rewind_to(0);
    REQUIRE(z.empty());
    REQUIRE(z.size() == 0);
    z.append("rebuilt\n");
    REQUIRE(z.to_string() == "rebuilt\n");
}

TEST_CASE("GCodeString LineCursor matches getline", "[GCodeString]")
{
    // Multi-block content whose final line has no trailing '\n'.
    GCodeString  gs;
    std::string  ref;
    std::mt19937 rng(5);
    for (int i = 0; i < 1200; ++i) {
        std::string line = random_line(rng, 600) + "\n";
        gs.append(line);
        ref += line;
    }
    gs.append("last line, no newline");
    ref += "last line, no newline";

    GCodeString::LineCursor cur(gs);
    std::string_view        line;
    size_t                  gstart = 0, glen = 0;
    auto                    ref_lines = reference_lines(ref);
    size_t                  li = 0, walked = 0;
    while (cur.next(line, gstart, glen)) {
        REQUIRE(li < ref_lines.size());
        REQUIRE(line == ref_lines[li]);
        REQUIRE(gstart == walked);
        REQUIRE(glen == (li + 1 < ref_lines.size() ? line.size() + 1 : line.size()));
        walked += glen;
        ++li;
    }
    REQUIRE(li == ref_lines.size());
    REQUIRE(cur.offset() == gs.size());

    // Empty string reports false immediately.
    GCodeString             empty;
    GCodeString::LineCursor cur2(empty);
    REQUIRE(!cur2.next(line, gstart, glen));
    REQUIRE(cur2.offset() == 0);

    // A single jumbo line (bigger than one block) followed by a normal line.
    GCodeString       j;
    const std::string jumbo_line(GCodeString::BLOCK_SIZE + 64 * 1024 - 4, 'Z');
    j.append(jumbo_line);
    j.append('\n');
    j.append("normal\n");
    GCodeString::LineCursor cur3(j);
    REQUIRE(cur3.next(line, gstart, glen));
    REQUIRE(gstart == 0);
    REQUIRE(glen == jumbo_line.size() + 1);
    REQUIRE(line.size() == jumbo_line.size());
    REQUIRE(cur3.next(line, gstart, glen));
    REQUIRE(line == "normal");
    REQUIRE(gstart == jumbo_line.size() + 1);
    REQUIRE(!cur3.next(line, gstart, glen));
}

TEST_CASE("GCodeString equals and ranged append", "[GCodeString]")
{
    std::mt19937 rng(2024);
    GCodeString  gs;
    std::string  ref;
    for (int i = 0; i < 2500; ++i) {
        std::string line = "N" + std::to_string(i) + " " + random_line(rng, 450) + "\n";
        gs.append(line);
        ref += line;
    }
    REQUIRE(gs.size() > BLOCK);

    REQUIRE(gs.equals(ref));
    REQUIRE(!gs.equals(ref.substr(0, ref.size() - 1)));
    REQUIRE(!gs.equals(ref + "x"));
    GCodeString g1("G1");
    REQUIRE(g1.equals("G1"));
    REQUIRE(!g1.equals("G2"));
    GCodeString g0;
    REQUIRE(g0.equals(""));

    // Ranged appends across block boundaries, various start/length combos.
    std::vector<std::pair<size_t, size_t>> ranges = {
        {0, 10}, {7, ref.size()}, {BLOCK - 50, BLOCK + 50}, {gs.size() - 100, gs.size()}, {12345, 12345}, {0, gs.size()},
    };
    for (auto& r : ranges) {
        GCodeString dst;
        dst.append(gs, r.first, r.second);
        REQUIRE(dst.size() == r.second - r.first);
        REQUIRE(dst.to_string() == ref.substr(r.first, r.second - r.first));
        check_block_invariants(dst);
    }

    // Chaining via the returned reference.
    GCodeString chained;
    chained.append(gs, 0, 10).append(gs, 10, 25).append("END\n");
    REQUIRE(chained.to_string() == ref.substr(0, 25) + "END\n");
}

TEST_CASE("GCodeString clear and buffer reuse", "[GCodeString]")
{
    std::mt19937 rng(31337);
    GCodeString  gs;
    for (int round = 0; round < 100; ++round) {
        std::string  ref;
        const size_t total = 600 * 1024 + round * 100; // spans 2+ blocks
        while (ref.size() < total)
            ref += "round " + std::to_string(round) + " " + random_line(rng, 200) + "\n";
        gs.append(ref);
        REQUIRE(gs.size() == ref.size());
        REQUIRE(gs.equals(ref));
        gs.clear();
        REQUIRE(gs.empty());
        REQUIRE(gs.size() == 0);
        REQUIRE(gs.to_string().empty());
    }
    // The object stays usable for jumbo content after many clear() cycles.
    std::string jumbo(GCodeString::BLOCK_SIZE + 1024, 'Q');
    gs.append(jumbo);
    gs.append('\n');
    REQUIRE(gs.to_string() == jumbo + "\n");
}

TEST_CASE("GCodeString multithreaded smoke", "[GCodeString]")
{
    std::atomic<bool>        ok{true};
    std::vector<std::thread> threads;
    for (int t = 0; t < 4; ++t) {
        threads.emplace_back([&, t]() {
            std::mt19937 rng(size_t(t) * 7919 + 1);
            for (int round = 0; round < 8; ++round) {
                GCodeString a, b;
                std::string refa, refb;
                for (int i = 0; i < 300; ++i) {
                    std::string la = random_line(rng, 700) + "\n";
                    std::string lb = random_line(rng, 300) + "\n";
                    a.append(la);
                    b.append(lb);
                    refa += la;
                    refb += lb;
                }
                a.append(std::move(b));
                if (!(a.to_string() == refa + refb) || !b.empty())
                    ok = false;
                GCodeString copy = a;
                if (!(copy.to_string() == refa + refb))
                    ok = false;
                const size_t half = refa.size() + refb.size() / 2;
                a.rewind_to(half);
                if (!(a.to_string() == (refa + refb).substr(0, half)))
                    ok = false;
                a.clear();
                a.append("done\n");
                if (!(a.to_string() == "done\n"))
                    ok = false;
            }
        });
    }
    for (auto& th : threads)
        th.join();
    REQUIRE(ok.load());
}

TEST_CASE("GCodeString deep copy and move semantics", "[GCodeString]")
{
    GCodeString src;
    src.append("G28\nG1 X10\nG1 Y10\n");

    GCodeString copy(src);
    REQUIRE(copy.to_string() == "G28\nG1 X10\nG1 Y10\n");
    src.append("appended to source\n");
    REQUIRE(copy.to_string() == "G28\nG1 X10\nG1 Y10\n");
    copy.append("appended to copy\n");
    REQUIRE(src.to_string() == "G28\nG1 X10\nG1 Y10\nappended to source\n");

    GCodeString assigned;
    assigned.append("junk\n");
    assigned = src;
    REQUIRE(assigned.to_string() == src.to_string());
    assigned.append("changed\n");
    REQUIRE(assigned.to_string() != src.to_string());

    GCodeString moved(std::move(src));
    REQUIRE(moved.to_string() == "G28\nG1 X10\nG1 Y10\nappended to source\n");
    REQUIRE(src.empty());
    REQUIRE(src.size() == 0);
    // Moved-from object is a valid empty GCodeString.
    src.append("reuse after move\n");
    REQUIRE(src.to_string() == "reuse after move\n");

    GCodeString move_assigned;
    move_assigned.append("old\n");
    move_assigned = std::move(moved);
    REQUIRE(move_assigned.to_string() == "G28\nG1 X10\nG1 Y10\nappended to source\n");
    REQUIRE(moved.empty());
}
