#pragma once

#include <algorithm>
#include <bit>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace lexmask {

inline constexpr std::size_t kBlockSize = 64;
inline constexpr std::size_t npos = std::numeric_limits<std::size_t>::max();

// Bit i of a mask <=> byte i of the 64-byte block has that property.
struct Masks {
  std::uint64_t single_quote{};
  std::uint64_t double_quote{};
  std::uint64_t backslash{};
  std::uint64_t hash{};
  std::uint64_t colon{};
  std::uint64_t newline{};
  std::uint64_t pipe_or_greater{};
  std::uint64_t blank{};  // ' ', '\t', '\r'
  std::uint64_t dash{};   // '-'
};

using Field = std::uint64_t Masks::*;

// Scalar classifier. block.size() must be <= 64; bits >= size stay zero.
[[nodiscard]] constexpr Masks classify_block(std::string_view block) noexcept {
  assert(block.size() <= kBlockSize);
  Masks m;
  const std::size_t n = std::min(block.size(), kBlockSize);
  for (std::size_t i = 0; i < n; ++i) {
    const std::uint64_t bit = std::uint64_t{1} << i;
    switch (block[i]) {
      case '\'':
        m.single_quote |= bit;
        break;
      case '"':
        m.double_quote |= bit;
        break;
      case '\\':
        m.backslash |= bit;
        break;
      case '#':
        m.hash |= bit;
        break;
      case ':':
        m.colon |= bit;
        break;
      case '\n':
        m.newline |= bit;
        break;
      case '|':
      case '>':
        m.pipe_or_greater |= bit;
        break;
      case ' ':
      case '\t':
      case '\r':
        m.blank |= bit;
        break;
      case '-':
        m.dash |= bit;
        break;
      default:
        break;
    }
  }
  return m;
}

struct Range {
  std::size_t begin{};
  std::size_t end{};  // exclusive
};

struct Resolution {
  std::vector<Range> quoted;  // includes both delimiters
  std::vector<Range> opaque;
  std::vector<Range> comment;  // from the '#' to end of line (exclusive)
  std::vector<std::size_t> comment_starts;
  std::vector<std::size_t> block_headers;  // position of the '|' / '>'
};

// Walks the complete per-block masks as one logical bit string.
class Resolver {
 public:
  Resolver(std::string_view text, std::span<const Masks> raw) noexcept
      : text_(text), raw_(raw), size_(text.size()) {}

  [[nodiscard]] Resolution run() const {
    Resolution r;
    std::size_t cursor = 0;
    while (cursor < size_) {
      const std::size_t p = next_candidate(cursor);
      if (p == npos) break;

      // Candidate inside an opaque body: jump over it.
      if (!r.opaque.empty() && p >= r.opaque.back().begin &&
          p < r.opaque.back().end) {
        cursor = r.opaque.back().end;
        continue;
      }

      if (test(&Masks::hash, p)) {
        if (is_comment_start(p)) {
          const std::size_t eol = line_end(p);
          r.comment.push_back({p, eol});
          r.comment_starts.push_back(p);
          cursor = eol;
        } else {
          cursor = p + 1;  // '#' glued to a token: stays ambiguous
        }
        continue;
      }

      if (test(&Masks::single_quote, p) || test(&Masks::double_quote, p)) {
        if (!follows_indicator(p)) {
          cursor = p + 1;  // e.g. the apostrophe in `name: don't`
          continue;
        }
        const bool dq = test(&Masks::double_quote, p);
        const std::size_t close =
            dq ? find_double_close(p) : find_single_close(p);
        if (close == npos) {
          // Unterminated on this line => multiline quoted scalar (unsupported).
          r.opaque.push_back({p, size_});
          break;
        }
        r.quoted.push_back({p, close + 1});
        cursor = close + 1;
        continue;
      }

      // Remaining candidate kind: '|' or '>'.
      if (follows_indicator(p)) {
        r.block_headers.push_back(p);
        const std::size_t eol = line_end(p);
        if (eol < size_) {  // else: header on the last line, no body
          const std::size_t body = eol + 1;
          const std::size_t end = block_end(body, line_indent(p));
          if (end > body) r.opaque.push_back({body, end});
        }
        cursor =
            p + 1;  // rest of the header line (e.g. a comment) is still ours
      } else {
        cursor = p + 1;  // e.g. `a: x > y`
      }
    }
    return r;
  }

 private:
  std::string_view text_;
  std::span<const Masks> raw_;
  std::size_t size_;

  [[nodiscard]] bool test(Field f, std::size_t pos) const noexcept {
    assert(pos < size_);
    return ((raw_[pos / kBlockSize].*f) >> (pos % kBlockSize)) & 1u;
  }

  // First set bit of `f` at global position >= from, or npos.
  [[nodiscard]] std::size_t next_set(Field f, std::size_t from) const noexcept {
    std::size_t b = from / kBlockSize;
    if (b >= raw_.size()) return npos;
    std::uint64_t w = (raw_[b].*f) & (~std::uint64_t{0} << (from % kBlockSize));
    for (;;) {
      if (w != 0)
        return b * kBlockSize + static_cast<std::size_t>(std::countr_zero(w));
      if (++b >= raw_.size()) return npos;
      w = raw_[b].*f;
    }
  }

  [[nodiscard]] std::size_t next_candidate(std::size_t from) const noexcept {
    return std::min({
        next_set(&Masks::single_quote, from),
        next_set(&Masks::double_quote, from),
        next_set(&Masks::hash, from),
        next_set(&Masks::pipe_or_greater, from),
    });
  }

  // Position of the terminating '\n' of the line containing `from`, or size_.
  [[nodiscard]] std::size_t line_end(std::size_t from) const noexcept {
    const std::size_t e = next_set(&Masks::newline, from);
    return e == npos ? size_ : e;
  }

  [[nodiscard]] bool is_comment_start(std::size_t p) const noexcept {
    return p == 0 || test(&Masks::newline, p - 1) || test(&Masks::blank, p - 1);
  }

  // "first non-blank character after ':' or '-'"
  [[nodiscard]] bool follows_indicator(std::size_t p) const noexcept {
    std::size_t q = p;
    while (q > 0 && test(&Masks::blank, q - 1)) --q;
    return q > 0 && (test(&Masks::colon, q - 1) || test(&Masks::dash, q - 1));
  }

  // Closing '"' of the string opened at `open`: the next '"' on the line that
  // is not preceded by an odd run of backslashes. npos if the line ends first.
  [[nodiscard]] std::size_t find_double_close(std::size_t open) const noexcept {
    const std::size_t eol = line_end(open);
    std::size_t from = open + 1;
    for (;;) {
      const std::size_t q = next_set(&Masks::double_quote, from);
      if (q == npos || q >= eol) return npos;
      std::size_t run = 0;
      while (q - run - 1 > open && test(&Masks::backslash, q - run - 1)) ++run;
      if ((run & 1u) == 0) return q;
      from = q + 1;
    }
  }

  // Closing '\'' of the string opened at `open`: skips doubled pairs ''.
  [[nodiscard]] std::size_t find_single_close(std::size_t open) const noexcept {
    const std::size_t eol = line_end(open);
    std::size_t from = open + 1;
    for (;;) {
      const std::size_t q = next_set(&Masks::single_quote, from);
      if (q == npos || q >= eol) return npos;
      if (q + 1 < eol && test(&Masks::single_quote, q + 1)) {
        from = q + 2;
        continue;
      }
      return q;
    }
  }

  // Number of leading spaces on the line containing p.
  [[nodiscard]] std::size_t line_indent(std::size_t p) const noexcept {
    std::size_t ls = p;
    while (ls > 0 && !test(&Masks::newline, ls - 1)) --ls;
    std::size_t i = ls;
    while (i < size_ && text_[i] == ' ') ++i;
    return i - ls;
  }

  // First line start >= body whose line is non-blank and indented <=
  // header_indent.
  [[nodiscard]] std::size_t block_end(
      std::size_t body, std::size_t header_indent) const noexcept {
    std::size_t ls = body;
    while (ls < size_) {
      const std::size_t eol = line_end(ls);
      std::size_t i = ls;
      while (i < eol && text_[i] == ' ') ++i;
      std::size_t j = i;
      while (j < eol &&
             (text_[j] == ' ' || text_[j] == '\t' || text_[j] == '\r'))
        ++j;
      const bool blank_line = (j == eol);
      if (!blank_line && (i - ls) <= header_indent) return ls;
      ls = eol + 1;
    }
    return size_;
  }
};

struct Block {
  Masks raw{};
  std::uint64_t valid{};  // bits < number of bytes in this block

  // --- rasterised results of the sequential pass --------------------------
  std::uint64_t quoted_region{};  // confirmed quoted bytes, delimiters included
  std::uint64_t opaque_region{};
  std::uint64_t comment_region{};  // '#'..end of line
  std::uint64_t comment_start{};
  std::uint64_t block_header{};

  // --- derived purely with word-wide bit operations -----------------------
  std::uint64_t line_start{};  // byte is the first of its line
  std::uint64_t preceded_by_blank_or_line_start{};
  std::uint64_t followed_by_blank_or_eol{};
  std::uint64_t possible_comments{};   // hash & ~quoted
  std::uint64_t confirmed_comments{};  // possible & ~opaque & preceded
  std::uint64_t ambiguous_hashes{};
  std::uint64_t structural_colons{};
  std::uint64_t structural{};  // structural_colons | block_header
  std::uint64_t confirmed{};   // comment_region | quoted_region | structural
  std::uint64_t ambiguous{};   // unresolved candidates
  std::uint64_t opaque{};      // == opaque_region, named for the 3 categories
};

struct Analysis {
  std::string text;
  std::vector<Block> blocks;
  // One char per input byte: S Q C ? O or ' ' (see legend in the demo).
  std::string annotation;
};

namespace detail {

constexpr void set_range(std::vector<Block>& blocks,
                         std::uint64_t Block::* field, std::size_t begin,
                         std::size_t end) {
  while (begin < end) {
    const std::size_t blk = begin / kBlockSize;
    const unsigned off = static_cast<unsigned>(begin % kBlockSize);
    const std::size_t n = std::min<std::size_t>(end - begin, kBlockSize - off);
    const std::uint64_t bits = n == kBlockSize
                                   ? ~std::uint64_t{0}
                                   : (((std::uint64_t{1} << n) - 1) << off);
    blocks[blk].*field |= bits;
    begin += n;
  }
}

constexpr void set_bit(std::vector<Block>& blocks, std::uint64_t Block::* field,
                       std::size_t pos) {
  blocks[pos / kBlockSize].*field |= std::uint64_t{1} << (pos % kBlockSize);
}

[[nodiscard]] constexpr char annotate(const Block& b, unsigned i) noexcept {
  const std::uint64_t bit = std::uint64_t{1} << i;
  if (b.opaque & bit) return 'O';
  if (b.comment_region & bit) return 'C';
  if (b.quoted_region & bit) return 'Q';
  if (b.structural & bit) return 'S';
  if (b.ambiguous & bit) return '?';
  return ' ';
}

}  // namespace detail

[[nodiscard]] inline Analysis analyze(std::string_view input) {
  Analysis out;
  out.text.assign(input);
  const std::string_view text = out.text;
  const std::size_t nb = (text.size() + kBlockSize - 1) / kBlockSize;

  // 1. Classify every 64-byte block (scalar loop; SIMD would replace only
  // this).
  std::vector<Masks> raw(nb);
  out.blocks.resize(nb);
  for (std::size_t b = 0; b < nb; ++b) {
    const std::size_t off = b * kBlockSize;
    const std::size_t len = std::min(kBlockSize, text.size() - off);
    raw[b] = classify_block(text.substr(off, len));
    out.blocks[b].raw = raw[b];
    out.blocks[b].valid =
        len == kBlockSize ? ~std::uint64_t{0} : ((std::uint64_t{1} << len) - 1);
  }

  // 2. Sequential resolution of quote openers / comment starts / block headers.
  const Resolution res = Resolver(text, raw).run();
  for (const Range& r : res.quoted)
    detail::set_range(out.blocks, &Block::quoted_region, r.begin, r.end);
  for (const Range& r : res.opaque)
    detail::set_range(out.blocks, &Block::opaque_region, r.begin, r.end);
  for (const Range& r : res.comment)
    detail::set_range(out.blocks, &Block::comment_region, r.begin, r.end);
  for (std::size_t p : res.comment_starts)
    detail::set_bit(out.blocks, &Block::comment_start, p);
  for (std::size_t p : res.block_headers)
    detail::set_bit(out.blocks, &Block::block_header, p);

  // 3. Everything else: whole-word bit operations with 1-bit carries across
  // blocks.
  std::uint64_t carry_newline =
      1;  // virtual '\n' before the input => offset 0 is a line start
  std::uint64_t carry_blank = 0;
  for (std::size_t b = 0; b < nb; ++b) {
    Block& k = out.blocks[b];
    const Masks& m = k.raw;

    k.line_start = (m.newline << 1) | carry_newline;
    const std::uint64_t after_blank = (m.blank << 1) | carry_blank;
    k.preceded_by_blank_or_line_start = (k.line_start | after_blank) & k.valid;
    carry_newline = m.newline >> 63;
    carry_blank = m.blank >> 63;

    // Lookahead: padding and end of input count as whitespace.
    const std::uint64_t ws = m.blank | m.newline;
    const std::uint64_t next_ws0 =
        (b + 1 < nb)
            ? ((out.blocks[b + 1].raw.blank | out.blocks[b + 1].raw.newline) &
               1u)
            : 1u;
    k.followed_by_blank_or_eol =
        (((ws | ~k.valid) >> 1) | (next_ws0 << 63)) & k.valid;

    // The demo's visual core:
    k.possible_comments = m.hash & ~k.quoted_region;

    const std::uint64_t live = k.possible_comments & ~k.opaque_region;
    k.confirmed_comments = live & k.preceded_by_blank_or_line_start;
    k.ambiguous_hashes =
        live & ~k.preceded_by_blank_or_line_start & ~k.comment_region;

    k.structural_colons = m.colon & ~k.quoted_region & ~k.opaque_region &
                          ~k.comment_region & k.followed_by_blank_or_eol;
    k.structural = k.structural_colons | k.block_header;
    k.confirmed = (k.comment_region | k.quoted_region | k.structural) & k.valid;
    k.opaque = k.opaque_region;

    const std::uint64_t candidates =
        (m.hash | m.colon | m.single_quote | m.double_quote) & k.valid;
    k.ambiguous = candidates & ~k.confirmed & ~k.opaque;

    // Internal consistency between the sequential pass and the bit-parallel
    // masks.
    const bool regions_disjoint = ((k.quoted_region & k.opaque_region) |
                                   (k.quoted_region & k.comment_region) |
                                   (k.opaque_region & k.comment_region)) == 0;
    if (!regions_disjoint || (k.confirmed_comments & ~k.comment_region) != 0 ||
        (k.comment_start & ~k.confirmed_comments) != 0) {
      throw std::logic_error(
          "lexmask: sequential pass and bit-parallel masks disagree in block " +
          std::to_string(b));
    }
  }

  // 4. Render one annotation char per byte.
  out.annotation.resize(text.size());
  for (std::size_t i = 0; i < text.size(); ++i)
    out.annotation[i] = detail::annotate(out.blocks[i / kBlockSize],
                                         static_cast<unsigned>(i % kBlockSize));
  return out;
}

// [begin, end) of every line, without the '\n'. A trailing '\n' does not create
// an empty line.
[[nodiscard]] inline std::vector<Range> split_lines(std::string_view text) {
  std::vector<Range> lines;
  std::size_t begin = 0;
  while (begin < text.size()) {
    std::size_t end = text.find('\n', begin);
    if (end == std::string_view::npos) end = text.size();
    lines.push_back({begin, end});
    begin = end + 1;
  }
  return lines;
}

}  // namespace lexmask