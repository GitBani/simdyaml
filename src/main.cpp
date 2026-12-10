
//   ./simdyaml                built-in sample input
//   ./simdyaml FILE           analyse FILE ('-' = stdin)
//   ./simdyaml --no-masks ... only the annotated source
#include <bit>
#include <cstdint>
#include <exception>
#include <fstream>
#include <iostream>
#include <iterator>
#include <print>
#include <string>
#include <string_view>

#include "lexmask.hpp"

constexpr std::string_view kSample =
    "name: simdyaml\n"
    "message: \"hello # not a comment\"\n"
    "description: 'don''t remove # either'\n"
    "enabled: true # real comment\n"
    "time: 12:30\n"
    "script: |\n"
    "  echo \"opaque # text\"\n"
    "next: value\n";

// Keep the display one column per byte: anything non-printable becomes '.'.
std::string printable(std::string_view s, bool show_newline = false) {
  std::string out(s);
  for (char& c : out) {
    if (c == '\n' && show_newline)
      c = '$';
    else if (c < 0x20 || c > 0x7E)
      c = '.';
  }
  return out;
}

std::string bits(std::uint64_t mask, std::size_t len) {
  std::string s(len, '0');
  for (std::size_t i = 0; i < len; ++i)
    if ((mask >> i) & 1u) s[i] = '1';
  return s;
}

std::string rtrim(std::string s) {
  while (!s.empty() && s.back() == ' ') s.pop_back();
  return s;
}

void print_annotated(const lexmask::Analysis& a) {
  std::println(
      "Legend: S structural  Q quoted  C comment  ? ambiguous candidate  O "
      "opaque (unsupported)\n");
  std::size_t n = 1;
  for (const auto& [b, e] : lexmask::split_lines(a.text)) {
    const std::string_view line = std::string_view(a.text).substr(b, e - b);
    const std::string ann = rtrim(a.annotation.substr(b, e - b));
    std::println("{:>3} | {}", n, printable(line));
    if (!ann.empty()) std::println("    | {}", ann);
    ++n;
  }
}

void print_masks(const lexmask::Analysis& a) {
  constexpr std::size_t label = 20;
  for (std::size_t b = 0; b < a.blocks.size(); ++b) {
    const auto& k = a.blocks[b];
    const std::size_t len = static_cast<std::size_t>(std::popcount(k.valid));
    const std::size_t off = b * lexmask::kBlockSize;
    std::println(
        "\n--- block {} (bytes {}..{}; bit i is printed at column i) ---", b,
        off, off + len - 1);
    const auto row = [&](std::string_view name, std::string_view value) {
      std::println("{:<{}}{}", name, label, value);
    };
    const auto mrow = [&](std::string_view name, std::uint64_t m) {
      row(name, bits(m, len));
    };
    row("source ($ = \\n):",
        printable(std::string_view(a.text).substr(off, len), true));
    mrow("hash candidates:", k.raw.hash);
    mrow("colon candidates:", k.raw.colon);
    mrow("quote candidates:", k.raw.single_quote | k.raw.double_quote);
    mrow("inside quotes:", k.quoted_region);
    mrow("possible comments:", k.possible_comments);
    mrow("confirmed comments:", k.confirmed_comments);
    mrow("ambiguous hashes:", k.ambiguous_hashes);
    mrow("opaque:", k.opaque);
    mrow("confirmed (all):", k.confirmed);
    mrow("ambiguous (all):", k.ambiguous);
  }
}

void print_summary(const lexmask::Analysis& a) {
  std::size_t confirmed = 0, ambiguous = 0, opaque = 0, hashes = 0, elim = 0,
              comments = 0;
  for (const auto& k : a.blocks) {
    confirmed += static_cast<std::size_t>(std::popcount(k.confirmed));
    ambiguous += static_cast<std::size_t>(std::popcount(k.ambiguous));
    opaque += static_cast<std::size_t>(std::popcount(k.opaque));
    hashes += static_cast<std::size_t>(std::popcount(k.raw.hash));
    elim +=
        static_cast<std::size_t>(std::popcount(k.raw.hash & k.quoted_region));
    comments += static_cast<std::size_t>(std::popcount(k.comment_start));
  }
  std::println("\nbytes: {}  blocks: {}", a.text.size(), a.blocks.size());
  std::println(
      "'#' candidates: {}  eliminated by quoted regions: {}  comment starts: "
      "{}",
      hashes, elim, comments);
  std::println(
      "categories (bytes/candidates): confirmed={}  ambiguous={}  opaque={}",
      confirmed, ambiguous, opaque);
  std::println(
      "\nScalar 64-bit classifier, restricted quote/comment subset. Not SIMD, "
      "not a YAML parser.");
}

int main(int argc, char** argv) {
  bool show_masks = true;
  std::string path;
  for (int i = 1; i < argc; ++i) {
    const std::string_view arg = argv[i];
    if (arg == "--no-masks")
      show_masks = false;
    else
      path = arg;
  }

  std::string input;
  if (path.empty()) {
    input = kSample;
  } else if (path == "-") {
    input.assign(std::istreambuf_iterator<char>(std::cin),
                 std::istreambuf_iterator<char>());
  } else {
    std::ifstream f(path, std::ios::binary);
    if (!f) {
      std::println(stderr, "cannot open {}", path);
      return 2;
    }
    input.assign(std::istreambuf_iterator<char>(f),
                 std::istreambuf_iterator<char>());
  }

  try {
    const lexmask::Analysis a = lexmask::analyze(input);
    print_annotated(a);
    if (show_masks) print_masks(a);
    print_summary(a);
  } catch (const std::exception& e) {
    std::println(stderr, "internal error: {}", e.what());
    return 1;
  }
  return 0;
}