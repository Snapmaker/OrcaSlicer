#ifndef slic3r_GCode_GCodeString_hpp_
#define slic3r_GCode_GCodeString_hpp_

#include <algorithm>
#include <array>
#include <cassert>
#include <cstddef>
#include <cstring>
#include <limits>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace Slic3r {

/*
 * Append-only chunked buffer used as the unified output buffer of the G-code
 * generation pipeline.
 *
 * Properties relied upon by the pipeline:
 *  - Content is only ever appended (rewind_to() truncates the tail for the
 *    PressureEqualizer line-removal fallback, nothing is ever inserted).
 *  - Lines can be extracted as zero-copy std::string_view's via LineCursor;
 *    the referenced bytes live inside a single block until the next mutation.
 *  - Views stay valid until the next non-const operation. Growing a partial
 *    line may move the tail's storage; sealed blocks do not move.
 *
 * There is intentionally NO c_str()/data() accessor: the block chain is not
 * contiguous, so code depending on contiguous memory must be rewritten (it
 * will fail to compile rather than silently break).
 *
 * Invariants maintained by every method:
 *  - I1: every block except the tail ends with '\n' (a line never crosses a
 *        block boundary; the only exception blocks are jumbo blocks carrying
 *        a single line longer than BLOCK_SIZE, which still end with '\n').
 *  - I2: blocks normally hold at most BLOCK_SIZE bytes. A partial line at
 *        the end of a block may grow that block beyond BLOCK_SIZE.
 *  - I3: m_cum.back() == m_size (m_cum is empty when the string is empty).
 *
 * Not thread-safe as an object. The block pool is thread_local, so distinct
 * GCodeString instances on distinct threads never share pooled buffers.
 */
class GCodeString
{
public:
    GCodeString() = default;

    explicit GCodeString(const char* s) { append(s); }

    explicit GCodeString(std::string_view s) { append(s); }

    // Move transfers block ownership. Hand-written instead of "= default":
    // a defaulted move would leave the scalar members (m_size, ...) of the
    // source unchanged while its vectors are emptied, breaking I3.
    GCodeString(GCodeString&& o) noexcept : m_blocks(std::move(o.m_blocks)), m_cum(std::move(o.m_cum)), m_size(o.m_size) { o.m_size = 0; }

    GCodeString& operator=(GCodeString&& o) noexcept
    {
        if (this != &o) {
            clear();
            m_blocks = std::move(o.m_blocks);
            m_cum    = std::move(o.m_cum);
            m_size   = o.m_size;
            o.m_size = 0;
        }
        return *this;
    }

    // Deep copy (per-block memcpy) for cold paths.
    GCodeString(const GCodeString& o) { copy_from(o); }
    GCodeString& operator=(const GCodeString& o)
    {
        if (this != &o)
            copy_from(o);
        return *this;
    }

    ~GCodeString() { release_all_blocks(); }

    // --------------------------------------------------------------------
    // append family. All return *this to allow chaining.
    // --------------------------------------------------------------------

    /*
     * Core append: copies len bytes and keeps every line inside one block.
     * Lines shorter than the tail capacity never cross a block boundary
     * (I1); a line longer than the block capacity grows the tail block into
     * a jumbo block sized to hold the whole line.
     */
    GCodeString& append(const char* ptr, size_t len)
    {
        while (len > 0) {
            if (m_blocks.empty() || m_blocks.back().sealed)
                push_tail_block();
            Block&       tail       = m_blocks.back();
            const size_t free_space = tail.capacity - tail.size;

            if (len <= free_space) {
                // The whole segment fits into the open tail block.
                std::memcpy(tail.data.get() + tail.size, ptr, len);
                tail.size += len;
                m_size += len;
                m_cum.back() = m_size;
                // Seal only when the block is exactly full and ends at a line
                // boundary. Sealing on every '\n' would give each short line
                // its own 512K block; not sealing a full block ending with
                // '\n' would force the next append to grow it (jumbo path).
                if (tail.size == tail.capacity && tail.data[tail.size - 1] == '\n')
                    tail.sealed = true;
                return *this;
            }

            // The segment does not fit. Flush only up to the last '\n' that
            // still fits into the tail block, then seal it, so the next line
            // starts a fresh block and no line is split.
            const size_t window = free_space;
            const size_t k      = find_last_newline(ptr, window);
            if (k != npos) {
                const size_t take = k + 1;
                std::memcpy(tail.data.get() + tail.size, ptr, take);
                tail.size += take;
                m_size += take;
                m_cum.back() = m_size;
                seal_tail();
                ptr += take;
                len -= take;
                continue;
            }

            // No '\n' fits into the remaining free space. Two cases:
            if (tail.size > 0 && tail.data[tail.size - 1] == '\n') {
                // The tail ends at a line boundary: the pending line simply
                // does not fit in the remaining space of this block. Seal it
                // and rotate to a fresh block instead of growing: ordinary
                // (<= BLOCK_SIZE) lines must never produce oversized blocks.
                seal_tail();
                push_tail_block();
                continue;
            }
            // The tail holds a partial line, so the line being written
            // started in this block: grow the tail so the whole line (up to
            // and including its '\n'), or the whole segment when it contains
            // no '\n', stays in one block.
            size_t nl = npos;
            for (size_t i = 0; i < len; ++i)
                if (ptr[i] == '\n') {
                    nl = i;
                    break;
                }
            const size_t take = (nl == npos) ? len : nl + 1;
            const size_t need = tail.size + take;
            if (need > tail.capacity)
                grow_tail(need);
            std::memcpy(tail.data.get() + tail.size, ptr, take);
            tail.size += take;
            m_size += take;
            m_cum.back() = m_size;
            if (nl != npos)
                seal_tail();
            ptr += take;
            len -= take;
            // Without a '\n' the segment is fully consumed and the tail stays
            // open: the current line may be continued by later appends.
        }
        return *this;
    }

    GCodeString& append(std::string_view sv) { return append(sv.data(), sv.size()); }
    GCodeString& append(const std::string& s) { return append(s.data(), s.size()); }
    GCodeString& append(const char* s) { return s ? append(s, std::strlen(s)) : *this; }
    GCodeString& append(char c) { return append(&c, 1); }

    /*
     * Appends the content of o block by block (byte copies through the line
     * splitting logic; content is preserved exactly).
     */
    GCodeString& append(const GCodeString& o)
    {
        if (this == &o) {
            // Self append: iterating our own blocks while appending to them
            // would invalidate the loop (block pushes / tail growth).
            GCodeString copy(o);
            return append(std::move(copy));
        }
        for (const Block& b : o.m_blocks)
            if (b.size > 0)
                append(b.data.get(), b.size);
        return *this;
    }

    /*
     * Block-stealing append. Moves o's blocks into this string with zero byte
     * copies. Falls back to the copying append when the tail of this string
     * holds a partial line: splicing o's sealed blocks after it would produce
     * a line crossing blocks (I1 violation).
     */
    GCodeString& append(GCodeString&& o)
    {
        if (this == &o)
            return *this;
        if (o.m_size == 0) {
            return *this;
        }
        if (empty()) {
            *this = std::move(o);
            return *this;
        }
        // Small snippets should fill the current tail instead of retaining one
        // mostly empty 512K allocation each. Large layers still transfer blocks.
        if (o.m_size <= SMALL_APPEND_LIMIT && !m_blocks.back().sealed && o.m_size <= m_blocks.back().capacity - m_blocks.back().size) {
            append(static_cast<const GCodeString&>(o));
            o.clear();
            return *this;
        }
        bool tail_midline = false;
        if (!m_blocks.empty()) {
            const Block& t = m_blocks.back();
            tail_midline   = t.size > 0 && !t.sealed && t.data[t.size - 1] != '\n';
        }
        if (tail_midline) {
            // Cannot splice o's blocks after our partial line: copy instead.
            append(static_cast<const GCodeString&>(o));
            o.clear();
            return *this;
        }

        // Drop an empty tail block so the stolen blocks never sit above a
        // content-less non-tail block.
        if (!m_blocks.empty() && m_blocks.back().size == 0) {
            release_block(std::move(m_blocks.back().data), m_blocks.back().capacity);
            m_blocks.pop_back();
            m_cum.pop_back();
        }
        // Reserve geometrically: reserving exactly size()+n on every splice
        // makes a sequence of small moves quadratic in the number of blocks.
        const size_t needed = m_blocks.size() + o.m_blocks.size();
        if (needed > m_blocks.capacity())
            m_blocks.reserve(std::max(needed, m_blocks.capacity() * 2));
        if (needed > m_cum.capacity())
            m_cum.reserve(std::max(needed, m_cum.capacity() * 2));
        for (Block& b : o.m_blocks) {
            if (b.size == 0)
                continue;
            m_size += b.size;
            m_cum.push_back(m_size);
            m_blocks.push_back(std::move(b));
        }
        // o's open tail (last byte != '\n') legally becomes our open tail.
        o.clear();
        return *this;
    }

    /*
     * Appends the byte range [begin, end) of src, possibly spanning blocks.
     * Raw copy: the range may start / end in the middle of a line.
     */
    GCodeString& append(const GCodeString& src, size_t begin, size_t end)
    {
        assert(begin <= end);
        assert(end <= src.m_size);
        if (this == &src) {
            // Self ranged append: see append(const GCodeString&).
            GCodeString copy(src);
            return append(copy, begin, end);
        }
        while (begin < end) {
            const size_t b           = src.block_of(begin);
            const size_t block_start = b ? src.m_cum[b - 1] : 0;
            const size_t block_end   = block_start + src.m_blocks[b].size;
            const size_t chunk_end   = std::min(end, block_end);
            append(src.m_blocks[b].data.get() + (begin - block_start), chunk_end - begin);
            begin = chunk_end;
        }
        return *this;
    }

    GCodeString& operator+=(const char* s) { return append(s); }
    GCodeString& operator+=(char c) { return append(c); }
    GCodeString& operator+=(std::string_view sv) { return append(sv); }
    GCodeString& operator+=(const std::string& s) { return append(s); }
    GCodeString& operator+=(const GCodeString& o) { return append(o); }
    GCodeString& operator+=(GCodeString&& o) { return append(std::move(o)); }

    // --------------------------------------------------------------------
    // Queries.
    // --------------------------------------------------------------------

    size_t size() const { return m_size; }
    bool   empty() const { return m_size == 0; }

    /*
     * Random access with O(1) block translation for the common all-512K case.
     * idx must be < size().
     */
    char at(size_t idx) const
    {
        assert(idx < m_size);
        const size_t b   = block_of(idx);
        const size_t off = idx - (b ? m_cum[b - 1] : 0);
        return m_blocks[b].data[off];
    }

    /*
     * Zero-copy view of len bytes at idx. Must not cross a block boundary
     * (asserted); use LineCursor / for_each_block for line and block walks.
     */
    std::string_view view_at(size_t idx, size_t len) const
    {
        assert(idx + len <= m_size);
        if (len == 0)
            return std::string_view();
        const size_t b   = block_of(idx);
        const size_t off = idx - (b ? m_cum[b - 1] : 0);
        assert(off + len <= m_blocks[b].size && "view_at must not cross a block boundary");
        return std::string_view(m_blocks[b].data.get() + off, len);
    }

    /*
     * Whole-content comparison against a contiguous string, e.g. equals("G1").
     */
    bool equals(std::string_view sv) const
    {
        if (sv.size() != m_size)
            return false;
        size_t off = 0;
        for (const Block& b : m_blocks) {
            if (b.size == 0)
                continue;
            if (std::memcmp(b.data.get(), sv.data() + off, b.size) != 0)
                return false;
            off += b.size;
        }
        return true;
    }

    // Flattens the block chain into a contiguous string (cold path).
    std::string to_string() const
    {
        std::string out;
        out.reserve(m_size);
        for (const Block& b : m_blocks)
            if (b.size > 0)
                out.append(b.data.get(), b.size);
        return out;
    }

    // --------------------------------------------------------------------
    // Structural operations.
    // --------------------------------------------------------------------

    /*
     * Truncates the tail to new_size bytes. The truncation point may fall in
     * the middle of a line: the affected block degrades to an open tail and
     * following appends continue that line (needed by the PressureEqualizer
     * fallback that deletes already emitted lines).
     */
    void rewind_to(size_t new_size)
    {
        assert(new_size <= m_size);
        if (new_size == m_size)
            return;
        if (new_size == 0) {
            clear();
            return;
        }
        const size_t b = block_of(new_size - 1);
        for (size_t i = b + 1; i < m_blocks.size(); ++i)
            release_block(std::move(m_blocks[i].data), m_blocks[i].capacity);
        m_blocks.resize(b + 1);
        m_cum.resize(b + 1);
        Block& tail = m_blocks.back();
        tail.size   = new_size - (b ? m_cum[b - 1] : 0);
        // The truncated block stays an OPEN tail. Re-sealing when the cut lands
        // on a '\n' would force the next append to push a fresh block: the
        // PressureEqualizer line-removal path rewinds thousands of times per
        // layer, which would mint one 512K block per rewind (measured: block
        // count == rewind count, ~150 bytes used per block). I1 is not
        // affected either way — a block is only sealed when it runs exactly
        // full at a line boundary inside append(), and the block-stealing
        // append() decides "midline" from the tail's last byte, not from the
        // sealed flag.
        tail.sealed = false;
        m_cum[b]    = new_size;
        m_size      = new_size;
        // An oversized (jumbo) tail buffer is kept: correctness first.
    }

    /*
     * Resets to empty. Full 512K blocks are recycled into the thread_local
     * pool (bounded by POOL_MAX_BLOCKS), jumbo buffers are freed.
     */
    void clear() noexcept
    {
        release_all_blocks();
        m_blocks.clear();
        m_cum.clear();
        m_size = 0;
    }

    // --------------------------------------------------------------------
    // Block / line iteration.
    // --------------------------------------------------------------------

    /*
     * Invokes f(const char* data, size_t len) for every non-empty block, in
     * order. The views stay valid until the next non-const operation.
     */
    template<class Fn> Fn for_each_block(Fn f) const
    {
        for (const Block& b : m_blocks)
            if (b.size > 0)
                f(b.data.get(), b.size);
        return f;
    }

    class LineCursor;

    // --------------------------------------------------------------------
    // Data layout.
    // --------------------------------------------------------------------
    static constexpr size_t BLOCK_SIZE = size_t(512) * 1024; // 1 << 19

private:
    struct Block
    {
        std::unique_ptr<char[]> data;
        size_t                  size     = 0;     // used bytes
        size_t                  capacity = 0;     // BLOCK_SIZE, or larger for a jumbo tail
        bool                    sealed   = false; // final content, ends with '\n'
    };

    static constexpr size_t BLOCK_SHIFT        = 19;
    static constexpr size_t SMALL_APPEND_LIMIT = BLOCK_SIZE / 8;
    static constexpr size_t POOL_MAX_BYTES     = size_t(4) * 1024 * 1024;
    static constexpr size_t POOL_MAX_BLOCKS    = POOL_MAX_BYTES / BLOCK_SIZE;
    static_assert(POOL_MAX_BLOCKS > 0, "the block pool must hold at least one standard block");
    static_assert(BLOCK_SIZE == (size_t(1) << BLOCK_SHIFT), "block_of fast path relies on this");
    static constexpr size_t npos = std::numeric_limits<size_t>::max();
    // Free 512K buffers, handed back by clear()/destruction. thread_local so
    // instances on different threads never share pooled memory.
    struct BlockPool
    {
        std::array<std::unique_ptr<char[]>, POOL_MAX_BLOCKS> buffers;
        size_t                                               size;
        BlockPool() noexcept : buffers{}, size(0) {}
    };
    inline static thread_local BlockPool s_pool;

    std::vector<Block>  m_blocks; // sealed blocks first, single open tail last
    std::vector<size_t> m_cum;    // m_cum[i] = total bytes of the first i+1 blocks
    size_t              m_size = 0;

    // Index of the block containing byte idx: smallest b with m_cum[b] > idx.
    // O(1) when all blocks are 512K (shift lands directly), binary search
    // fallback around the estimate for jumbo / rewind leftovers.
    size_t block_of(size_t idx) const
    {
        assert(!m_blocks.empty());
        assert(idx < m_size);
        const size_t n = m_blocks.size();
        size_t       h = std::min(idx >> BLOCK_SHIFT, n - 1);
        if (m_cum[h] > idx && (h == 0 || m_cum[h - 1] <= idx))
            return h;
        if (h + 1 < n && m_cum[h + 1] > idx && m_cum[h] <= idx)
            return h + 1;
        auto cum_not_greater = [](size_t c, size_t v) { return c <= v; };
        if (h > 0 && m_cum[h - 1] > idx)
            return size_t(std::lower_bound(m_cum.begin(), m_cum.begin() + h, idx, cum_not_greater) - m_cum.begin());
        return size_t(std::lower_bound(m_cum.begin() + h, m_cum.end(), idx, cum_not_greater) - m_cum.begin());
    }

    void push_tail_block()
    {
        m_blocks.emplace_back();
        Block& b   = m_blocks.back();
        b.capacity = BLOCK_SIZE;
        if (s_pool.size != 0) {
            b.data = std::move(s_pool.buffers[--s_pool.size]);
        } else {
            // Only written bytes are read. Value-initializing the entire block
            // would clear 512K even when the caller emits a single short line.
            b.data.reset(new char[BLOCK_SIZE]);
        }
        m_cum.push_back(m_size);
    }

    void seal_tail()
    {
        Block& tail = m_blocks.back();
        assert(tail.size > 0 && tail.data[tail.size - 1] == '\n');
        tail.sealed = true;
    }

    /*
     * Grows the tail block to hold at least need bytes. The displaced 512K
     * buffer is recycled into the pool; a displaced jumbo buffer is freed.
     */
    void grow_tail(size_t need)
    {
        Block& tail = m_blocks.back();
        assert(need > tail.capacity);
        // Geometric growth also bounds copying when a long line arrives in
        // many small appends.
        const size_t            cap = std::max(need, tail.capacity * 2);
        std::unique_ptr<char[]> buf(new char[cap]);
        std::memcpy(buf.get(), tail.data.get(), tail.size);
        release_block(std::move(tail.data), tail.capacity);
        tail.data     = std::move(buf);
        tail.capacity = cap;
    }

    // Returns a buffer to the thread_local pool when it is a plain 512K one
    // and the pool has room; otherwise it is simply freed.
    static void release_block(std::unique_ptr<char[]>&& buf, size_t capacity) noexcept
    {
        if (buf && capacity == BLOCK_SIZE && s_pool.size < POOL_MAX_BLOCKS)
            s_pool.buffers[s_pool.size++] = std::move(buf);
    }

    void release_all_blocks() noexcept
    {
        for (Block& b : m_blocks)
            if (b.data)
                release_block(std::move(b.data), b.capacity);
    }

    void copy_from(const GCodeString& o)
    {
        release_all_blocks();
        m_blocks.clear();
        m_cum.clear();
        m_blocks.reserve(o.m_blocks.size());
        m_cum.reserve(o.m_cum.size());
        for (const Block& b : o.m_blocks) {
            Block nb;
            nb.capacity = b.capacity;
            nb.size     = b.size;
            nb.sealed   = b.sealed;
            if (b.size > 0) {
                nb.data.reset(new char[b.capacity]);
                std::memcpy(nb.data.get(), b.data.get(), b.size);
            }
            m_blocks.push_back(std::move(nb));
        }
        m_cum  = o.m_cum;
        m_size = o.m_size;
    }

    static size_t find_last_newline(const char* p, size_t n)
    {
        while (n > 0) {
            if (p[n - 1] == '\n')
                return n - 1;
            --n;
        }
        return npos;
    }
};

/*
 * Sequential zero-copy line reader. Every returned view points into a single
 * block (I1), so it stays valid until the next non-const operation on the
 * GCodeString. getline semantics: the last line without a trailing '\n' is
 * still returned once, then next() reports false. An empty string reports
 * false immediately.
 */
class GCodeString::LineCursor
{
public:
    explicit LineCursor(const GCodeString& gs) : m_gs(&gs) {}

    /*
     * Fetches the next line.
     * line:   view of the line without the trailing '\n'
     * gstart: global index of the first byte of the line
     * glen:   line length including the '\n' (or up to the end of the string)
     * Returns false when the whole content has been consumed.
     */
    bool next(std::string_view& line, size_t& gstart, size_t& glen)
    {
        const auto& blocks = m_gs->m_blocks;
        while (m_blk < blocks.size()) {
            const Block& b = blocks[m_blk];
            if (m_off >= b.size) {
                ++m_blk;
                m_off = 0;
                continue;
            }
            const char*  base  = b.data.get() + m_off;
            const size_t avail = b.size - m_off;
            const void*  nl    = std::memchr(base, '\n', avail);
            gstart             = (m_blk ? m_gs->m_cum[m_blk - 1] : 0) + m_off;
            if (nl != nullptr) {
                const size_t pos = size_t(static_cast<const char*>(nl) - base);
                line             = std::string_view(base, pos);
                glen             = pos + 1;
                m_off += pos + 1;
            } else {
                // Only reachable for the open tail block (sealed blocks end
                // with '\n'): final line without a trailing newline.
                line  = std::string_view(base, avail);
                glen  = avail;
                m_off = b.size;
            }
            return true;
        }
        return false;
    }

    // Global index of the first byte not yet consumed.
    size_t offset() const
    {
        if (m_blk >= m_gs->m_blocks.size())
            return m_gs->m_size;
        return (m_blk ? m_gs->m_cum[m_blk - 1] : 0) + m_off;
    }

private:
    const GCodeString* m_gs;
    size_t             m_blk = 0; // current block index
    size_t             m_off = 0; // offset inside the current block
};

} // namespace Slic3r

#endif
