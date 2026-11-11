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

TEST_CASE("GCodeString independent copy and move semantics", "[GCodeString]")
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

TEST_CASE("GCodeString aligned ranges borrow and coalesce without text copies", "[GCodeString][GCodeArena]")
{
    auto        arena = GCodeString::make_arena();
    GCodeString source(arena);
    for (size_t i = 0; i < 10000; ++i)
        source.append("G1 X1 Y2 E3\n");
    REQUIRE(arena->statistics().allocated_pages == 1);
    const auto source_blocks = block_ranges(source);
    REQUIRE(source_blocks.size() == 1);

    GCodeString             output(arena);
    GCodeString::LineCursor cursor(source);
    std::string_view        line;
    size_t                  start = 0, length = 0;
    while (cursor.next(line, start, length))
        output.append(source, start, start + length);
    REQUIRE(output.equals(source.to_string()));
    REQUIRE(block_ranges(output) == source_blocks);
    REQUIRE(arena->statistics().allocated_pages == 1);

    // Publishing the source ranges does not seal every line or move any
    // published bytes when the producer continues writing its private tail.
    const std::string expected = output.to_string();
    source.append(std::string(BLOCK, 'x')).append("\nnext\n");
    REQUIRE(output.equals(expected));
    REQUIRE(block_ranges(output) == source_blocks);
    source.clear();
    REQUIRE(output.equals(expected));
}

TEST_CASE("GCodeString export moves borrow short text and preserve arena identity", "[GCodeString][GCodeArena]")
{
    auto        arena = GCodeString::make_arena();
    GCodeString output(arena);
    output.append("prefix\n");
    GCodeString part(arena);
    part.append("G1 X12\n");
    const auto original = block_ranges(part);
    output.append(std::move(part));
    REQUIRE(part.empty());
    REQUIRE(part.arena() == arena);
    REQUIRE(output.arena() == arena);
    REQUIRE(block_ranges(output).back() == original.front());
    REQUIRE(output.equals("prefix\nG1 X12\n"));
    part.append("reused\n");
    REQUIRE(output.equals("prefix\nG1 X12\n"));

    auto        other_arena = GCodeString::make_arena();
    GCodeString empty_destination(other_arena);
    empty_destination.append(std::move(part));
    REQUIRE(empty_destination.arena() == other_arena);
    REQUIRE(part.arena() == arena);
    REQUIRE(empty_destination.equals("reused\n"));
    REQUIRE(other_arena->statistics().live_pages == 0);
    const size_t source_pages = arena->statistics().allocated_pages;
    empty_destination.append("new destination bytes\n");
    REQUIRE(other_arena->statistics().live_pages == 1);
    REQUIRE(arena->statistics().allocated_pages == source_pages);
    REQUIRE(empty_destination.equals("reused\nnew destination bytes\n"));

    // Also exercise cursor handoff to a nonempty destination which has only
    // borrowed spans and no private page yet.
    auto        third_arena = GCodeString::make_arena();
    GCodeString borrowed_destination(third_arena);
    borrowed_destination.append(output, 0, output.size());
    part.append("another foreign tail\n");
    borrowed_destination.append(std::move(part));
    REQUIRE(third_arena->statistics().live_pages == 0);
    borrowed_destination.append("owned destination tail\n");
    REQUIRE(third_arena->statistics().live_pages == 1);
    REQUIRE(borrowed_destination.arena() == third_arena);
    REQUIRE(borrowed_destination.equals("prefix\nG1 X12\nanother foreign tail\nowned destination tail\n"));
}

TEST_CASE("GCodeString reuses its private output page across borrowed ranges", "[GCodeString][GCodeArena]")
{
    auto        arena = GCodeString::make_arena();
    GCodeString source(arena);
    source.append("original\n");
    const char* source_bytes = block_ranges(source).front().first;
    GCodeString output(arena);
    std::string expected;
    for (size_t i = 0; i < 2000; ++i) {
        output.append("changed\n");
        output.append(source, 0, source.size());
        expected += "changed\noriginal\n";
    }
    REQUIRE(output.equals(expected));
    REQUIRE(arena->statistics().allocated_pages == 2);
    REQUIRE(arena->statistics().live_pages == 2);
    size_t unchanged = 0;
    output.for_each_block([&](const char* ptr, size_t len) {
        if (ptr == source_bytes) {
            REQUIRE(len == source.size());
            ++unchanged;
        }
    });
    REQUIRE(unchanged == 2000);
    check_block_invariants(output);
    REQUIRE(cursor_joined_lines(output) == reference_joined_lines(expected));
}

TEST_CASE("GCodeString rewind and partial joins preserve published page ranges", "[GCodeString][GCodeArena]")
{
    auto        arena = GCodeString::make_arena();
    GCodeString source(arena);
    source.append("one\npartial");
    GCodeString snapshot(source);
    const char* original_one = source.view_at(0, 3).data();

    GCodeString output(arena);
    output.append(source, 0, source.size());
    output.append(" completed\nlast\n");
    REQUIRE(output.equals("one\npartial completed\nlast\n"));
    REQUIRE(output.view_at(0, 3).data() == original_one);
    REQUIRE(source.equals("one\npartial"));
    REQUIRE(snapshot.equals("one\npartial"));

    source.rewind_to(6); // inside the still-published partial line
    source.append("new\n");
    REQUIRE(source.equals("one\npanew\n"));
    REQUIRE(snapshot.equals("one\npartial"));
    REQUIRE(output.equals("one\npartial completed\nlast\n"));
    REQUIRE(snapshot.view_at(0, 3).data() == original_one);

    snapshot.rewind_to(4); // at a line boundary, then append a new span
    snapshot.append("different\n");
    REQUIRE(snapshot.equals("one\ndifferent\n"));
    REQUIRE(output.equals("one\npartial completed\nlast\n"));
    check_block_invariants(source);
    check_block_invariants(snapshot);
    check_block_invariants(output);
}

TEST_CASE("GCodeString partial feedrate edits reuse unpublished private page space", "[GCodeString][GCodeArena]")
{
    auto              arena = GCodeString::make_arena();
    const std::string line  = "G1 X1 Y2 F1200 E3\n";
    const size_t      value = line.find("1200");
    GCodeString       source(arena);
    std::string       original;
    for (size_t i = 0; i < 2000; ++i) {
        source.append(line);
        original += line;
    }
    REQUIRE(arena->statistics().allocated_pages == 1);

    GCodeString output(arena);
    std::string expected;
    for (size_t i = 0; i < 2000; ++i) {
        const size_t start = i * line.size();
        // CoolingBuffer's actual shape: borrow an incomplete line prefix,
        // replace F's numeric text, then join the unchanged suffix.
        output.append(source, start, start + value);
        output.append("900");
        output.append(source, start + value + 4, start + line.size());
        expected += "G1 X1 Y2 F900 E3\n";
        if (i % 3 == 0) {
            output.append(source, start, start + line.size());
            expected += line;
        }
    }
    REQUIRE(output.equals(expected));
    REQUIRE(source.equals(original));
    REQUIRE(arena->statistics().allocated_pages == 2);
    REQUIRE(arena->statistics().live_pages == 2);
    check_block_invariants(output);
    REQUIRE(cursor_joined_lines(output) == reference_joined_lines(expected));
}

TEST_CASE("GCodeString ranges keep their source arena alive across owners", "[GCodeString][GCodeArena]")
{
    auto                              output_arena = GCodeString::make_arena();
    GCodeString                       output(output_arena);
    std::weak_ptr<GCodeString::Arena> source_owner;
    {
        auto source_arena = GCodeString::make_arena();
        source_owner      = source_arena;
        GCodeString source(source_arena);
        source.append("retained\n");
        output.append(source, 0, source.size());
        source.clear();
    }
    REQUIRE_FALSE(source_owner.expired());
    REQUIRE(output.arena() == output_arena);
    REQUIRE(output.equals("retained\n"));
    output.clear();
    REQUIRE(source_owner.expired());
    REQUIRE(output.arena() == output_arena);
}

TEST_CASE("GCodeArena recycles only unpinned pages within its free budget", "[GCodeString][GCodeArena]")
{
    auto                     arena = GCodeString::make_arena();
    std::vector<GCodeString> builders;
    for (size_t i = 0; i < 20; ++i) {
        builders.emplace_back(arena);
        builders.back().append("pinned\n");
    }
    GCodeString pinned(builders.front());
    const auto  pinned_bytes = block_ranges(pinned);
    REQUIRE(arena->statistics().live_pages == 20);
    builders.clear();
    auto stats = arena->statistics();
    REQUIRE(stats.live_pages == 1);
    REQUIRE(stats.free_bytes <= GCodeString::Arena::MAX_FREE_BYTES);
    REQUIRE(stats.free_bytes == GCodeString::Arena::MAX_FREE_BYTES);

    GCodeString reused(arena);
    reused.append("new owner\n");
    REQUIRE(arena->statistics().reused_pages > stats.reused_pages);
    REQUIRE(block_ranges(pinned) == pinned_bytes);
    REQUIRE(pinned.equals("pinned\n"));
    reused.clear();
    pinned.clear();
    REQUIRE(arena->statistics().live_pages == 0);

    const size_t before = arena->statistics().free_bytes;
    GCodeString  jumbo(arena);
    jumbo.append(std::string(BLOCK + 127, 'J')).append('\n');
    REQUIRE(jumbo.size() == BLOCK + 128);
    jumbo.clear();
    REQUIRE(arena->statistics().live_pages == 0);
    REQUIRE(arena->statistics().free_bytes == before); // jumbo allocations are not pooled
}

TEST_CASE("GCodeArena cancellation releases builders while retained slices remain valid", "[GCodeString][GCodeArena]")
{
    auto        arena = GCodeString::make_arena();
    GCodeString retained(arena);
    try {
        GCodeString source(arena);
        source.append("before cancellation\n");
        retained.append(source, 0, source.size());
        GCodeString interrupted(arena);
        interrupted.append(source).append("unfinished");
        throw 17;
    } catch (int code) {
        REQUIRE(code == 17);
    }
    REQUIRE(retained.equals("before cancellation\n"));
    REQUIRE(arena->statistics().live_pages == 1);
    retained.clear();
    REQUIRE(arena->statistics().live_pages == 0);
}

TEST_CASE("GCodeString borrowed binary ranges and self appends match owning text", "[GCodeString][GCodeArena]")
{
    auto              arena = GCodeString::make_arena();
    GCodeString       source(arena);
    const std::string binary("G1 X1\0 tail\nG1 X2\npartial\0", 26);
    source.append(binary);
    GCodeString snapshot(source);
    GCodeString output(arena);
    output.append("joined:").append(source, 2, source.size()).append(" end\n");
    REQUIRE(output.equals("joined:" + binary.substr(2) + " end\n"));
    REQUIRE(snapshot.equals(binary));
    check_block_invariants(output);
    REQUIRE(cursor_joined_lines(output) == reference_joined_lines(output.to_string()));

    source.append(source, 0, source.size());
    REQUIRE(source.equals(binary + binary));
    source.append(source);
    REQUIRE(source.equals(binary + binary + binary + binary));
    REQUIRE(snapshot.equals(binary));
    check_block_invariants(source);
}

TEST_CASE("GCodeString randomized borrowed edits match std string", "[GCodeString][GCodeArena]")
{
    auto         arena = GCodeString::make_arena();
    GCodeString  source(arena);
    std::string  reference;
    std::mt19937 rng(63219);
    for (size_t i = 0; i < 1400; ++i) {
        std::string line = random_line(rng, 300 + rng() % 400) + '\n';
        source.append(line);
        reference += line;
    }
    source.append("unterminated");
    reference += "unterminated";
    for (size_t i = 0; i < 300; ++i) {
        size_t begin = rng() % (source.size() + 1);
        size_t end   = rng() % (source.size() + 1);
        if (begin > end)
            std::swap(begin, end);
        GCodeString output(arena);
        std::string expected = i % 2 ? "prefix\n" : "partial prefix";
        output.append(expected).append(source, begin, end);
        expected += reference.substr(begin, end - begin);
        GCodeString  published(output);
        const size_t cut = rng() % (output.size() + 1);
        output.rewind_to(cut);
        output.append("tail\n");
        REQUIRE(output.equals(expected.substr(0, cut) + "tail\n"));
        REQUIRE(published.equals(expected));
        REQUIRE(source.equals(reference));
        check_block_invariants(output);
        REQUIRE(cursor_joined_lines(output) == reference_joined_lines(output.to_string()));
    }
}

TEST_CASE("GCodeArena supports cross thread page handoff and independent builders", "[GCodeString][GCodeArena]")
{
    auto                     arena = GCodeString::make_arena();
    std::vector<GCodeString> inputs;
    for (size_t i = 0; i < 32; ++i) {
        inputs.emplace_back(arena);
        inputs.back().append("from producer\nretained tail");
    }
    std::atomic<bool>        ok{true};
    std::vector<std::thread> threads;
    for (size_t thread = 0; thread < 4; ++thread) {
        threads.emplace_back([&, thread]() {
            for (size_t index = thread; index < inputs.size(); index += 4) {
                GCodeString snapshot(inputs[index]);
                GCodeString output(arena);
                output.append(inputs[index]).append(" completed\n");
                inputs[index].rewind_to(5);
                inputs[index].append(" rewritten\n");
                inputs[index].clear();
                if (!snapshot.equals("from producer\nretained tail") || !output.equals("from producer\nretained tail completed\n"))
                    ok = false;
                for (size_t line = 0; line < 2000; ++line)
                    output.append("G1 X2 Y3 E4\n");
                if (output.arena() != arena)
                    ok = false;
            }
        });
    }
    for (auto& thread : threads)
        thread.join();
    REQUIRE(ok.load());
    REQUIRE(arena->statistics().live_pages == 0);
    REQUIRE(arena->statistics().free_bytes <= GCodeString::Arena::MAX_FREE_BYTES);
}


TEST_CASE("Explicit copied ranges pack short commands across deleted source gaps", "[GCodeString][GCodeArena]")
{
    auto              arena = GCodeString::make_arena();
    GCodeString       source(arena), copied(arena), borrowed(arena);
    const std::string command = "G1 X1 Y2 E3\n";
    const std::string gap     = "G1 F1200 ;_EXTRUDE_SET_SPEED\n";
    std::string       expected;
    for (size_t i = 0; i < 2000; ++i) {
        source.append(command).append(gap);
        expected += command;
    }
    for (size_t i = 0; i < 2000; ++i) {
        const size_t start = i * (command.size() + gap.size());
        copied.append_copy(source, start, start + command.size());
        borrowed.append(source, start, start + command.size());
    }
    REQUIRE(copied.equals(expected));
    REQUIRE(borrowed.equals(expected));
    REQUIRE(block_ranges(source).size() == 1);
    REQUIRE(block_ranges(copied).size() == 1);
    REQUIRE(block_ranges(borrowed).size() == 2000);
    REQUIRE(block_ranges(copied).front().first != block_ranges(source).front().first);
    REQUIRE(block_ranges(borrowed).front().first == block_ranges(source).front().first);
    REQUIRE(arena->statistics().allocated_pages == 2);
    check_block_invariants(copied);
    REQUIRE(cursor_joined_lines(copied) == reference_joined_lines(expected));
}

TEST_CASE("Explicit copied ranges preserve binary partial and cross page edits", "[GCodeString][GCodeArena]")
{
    auto        arena = GCodeString::make_arena();
    GCodeString source(arena);
    std::string reference;
    for (size_t i = 0; i < 1200; ++i)
        reference += std::string(600, 'x') + "\n";
    reference[200] = '\0';
    source.append(reference);
    REQUIRE(block_ranges(source).size() > 1);
    const size_t begin = 17, end = reference.size() - 23;
    GCodeString  copied(arena);
    copied.append("partial prefix").append_copy(source, begin, end).append("joined tail\n");
    const std::string expected = "partial prefix" + reference.substr(begin, end - begin) + "joined tail\n";
    REQUIRE(copied.equals(expected));
    GCodeString  published(copied);
    const size_t cut = copied.size() / 2 + 13;
    copied.rewind_to(cut);
    copied.append_copy(source, 2, 777).append('\n');
    REQUIRE(copied.equals(expected.substr(0, cut) + reference.substr(2, 775) + '\n'));
    REQUIRE(published.equals(expected));
    REQUIRE(source.equals(reference));
    check_block_invariants(copied);
    REQUIRE(cursor_joined_lines(copied) == reference_joined_lines(copied.to_string()));

    GCodeString       self(arena);
    const std::string binary("abc\n\0def", 8);
    self.append(binary);
    self.append_copy(self, 1, 7);
    REQUIRE(self.equals(binary + binary.substr(1, 6)));
    check_block_invariants(self);
    const size_t unchanged = self.size();
    self.append_copy(self, 3, 3);
    REQUIRE(self.size() == unchanged);
}

TEST_CASE("Explicit copied ranges use the destination arena and do not retain source pages", "[GCodeString][GCodeArena]")
{
    auto                              destination_arena = GCodeString::make_arena();
    GCodeString                       copied(destination_arena);
    std::weak_ptr<GCodeString::Arena> source_owner;
    {
        auto source_arena = GCodeString::make_arena();
        source_owner      = source_arena;
        GCodeString source(source_arena);
        source.append("copied\n");
        copied.append_copy(source, 0, source.size());
        REQUIRE(source_arena->statistics().allocated_pages == 1);
        REQUIRE(destination_arena->statistics().live_pages == 1);
    }
    REQUIRE(source_owner.expired());
    REQUIRE(copied.arena() == destination_arena);
    REQUIRE(copied.equals("copied\n"));
}
