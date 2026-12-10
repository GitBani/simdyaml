#include <cstdlib>
#include <print>
#include <source_location>
#include <string>
#include <string_view>
#include <vector>

#include "lexmask.hpp"

int g_failures = 0;
int g_checks = 0;

void check(bool ok, std::string_view what,
           std::source_location loc = std::source_location::current()) {
  ++g_checks;
  if (!ok) {
    ++g_failures;
    std::println(stderr, "FAIL line {}: {}", loc.line(), what);
  }
}

void check_eq(std::string_view got, std::string_view want, std::string_view ctx,
              std::source_location loc = std::source_location::current()) {
  ++g_checks;
  if (got != want) {
    ++g_failures;
    std::println(stderr, "FAIL line {}: {}\n  got : [{}]\n  want: [{}]",
                 loc.line(), ctx, got, want);
  }
}

std::string ann(std::string_view input) {
  return lexmask::analyze(input).annotation;
}

std::string rep(std::size_t n, char c) { return std::string(n, c); }

// Per-line annotations, right-trimmed, joined with '/'.
std::string ann_lines(std::string_view input) {
  const auto a = lexmask::analyze(input);
  std::string out;
  for (const auto& [b, e] : lexmask::split_lines(a.text)) {
    std::string s = a.annotation.substr(b, e - b);
    while (!s.empty() && s.back() == ' ') s.pop_back();
    if (!out.empty()) out += '/';
    out += s;
  }
  return out;
}

void test_spec_examples() {
  check_eq(ann_lines("message: \"hello # world\"\n"),
           rep(7, ' ') + "S " + rep(15, 'Q'), "double quoted");
  check_eq(ann_lines("enabled: true # real comment"),
           rep(7, ' ') + "S" + rep(6, ' ') + rep(14, 'C'), "comment");
  check_eq(ann_lines("time: 12:30"), rep(4, ' ') + "S" + rep(3, ' ') + "?",
           "second colon ambiguous");
  check_eq(ann_lines("name: don't # c"),
           rep(4, ' ') + "S" + rep(4, ' ') + "?" + rep(2, ' ') + "CCC",
           "apostrophe");
  check_eq(ann_lines("url: a#b"), rep(3, ' ') + "S" + rep(2, ' ') + "?",
           "glued hash");
  check_eq(ann_lines("# note: \"x # y\""), rep(15, 'C'),
           "quotes inside comment are not openers");
  check_eq(ann_lines("k: a 'b # c' d"), " S   ?  " + rep(6, 'C'),
           "quote not after indicator");
  check_eq(ann_lines("- \"a # b\" # c"), rep(2, ' ') + rep(7, 'Q') + " CCC",
           "dash opener");

  const std::string demo =
      "name: simdyaml\n"
      "message: \"hello # not a comment\"\n"
      "description: 'don''t remove # either'\n"
      "enabled: true # real comment\n"
      "time: 12:30\n"
      "script: |\n"
      "  echo \"opaque # text\"\n"
      "next: value\n";
  const auto a = lexmask::analyze(demo);
  check(a.annotation[demo.find("# not")] == 'Q', "first # eliminated");
  check(a.annotation[demo.find("# either")] == 'Q', "second # eliminated");
  check(a.annotation[demo.find("# real")] == 'C', "real comment");
  check(a.annotation[demo.find("# text")] == 'O', "# in block body opaque");
  check(a.annotation[demo.find("next:") + 4] == 'S',
        "colon after block ends is structural again");
  check(a.annotation[demo.find('|')] == 'S', "block header indicator");
}

void test_block_scalars() {
  check_eq(ann_lines("k: |\n  x # y\nz: 1 # c\n"),
           " S S/" + rep(7, 'O') + "/ S" + rep(3, ' ') + rep(3, 'C'),
           "block scalar ends on dedent");
  check_eq(ann_lines("k: > # hdr\n  a\n\n  b\nz: 1"),
           " S S " + rep(5, 'C') + "/OOO//OOO/ S",
           "blank lines belong to block; header comment");
  check_eq(ann_lines("k: |"), " S S", "header at EOF, no body");
  check_eq(ann_lines("k: |\n"), " S S", "header then EOF");
  check_eq(ann_lines("k: | # c"), " S S " + rep(3, 'C'),
           "header comment on last line without newline");
  check_eq(ann_lines(">-\t>\r #"), rep(3, ' ') + "S" + rep(2, ' ') + "C",
           "header at EOF, glued indicators, comment");
  check_eq(ann_lines("a: x > y # c"), " S" + rep(7, ' ') + "CCC",
           "'>' mid-scalar is not a header");
  check_eq(ann_lines("- |\n  t\n- u # c"), "  S/OOO/" + rep(4, ' ') + "CCC",
           "sequence header");
}

void test_unterminated() {
  check_eq(ann_lines("a: \"x\nb: # c\n"), " S OO/" + rep(6, 'O'),
           "unterminated quote => rest opaque");
  check_eq(ann_lines("a: 'x\nb: 1"), " S OO/OOOO", "unterminated single");
  check_eq(ann_lines("a: \"x\\\" y\n"), " S OOOOOO",
           "escaped quote then EOL is unterminated");
}

void test_tiny_inputs() {
  check(lexmask::analyze("").annotation.empty(), "empty");
  check(lexmask::analyze("").blocks.empty(), "empty blocks");
  check_eq(ann("#"), "C", "lone hash");
  check_eq(ann(":"), "S", "lone colon");
  check_eq(ann("'"), "?", "lone quote");
  check_eq(ann("a:\n"), " S ", "colon before newline");
  check(ann("a:\r\nb: 1")[1] == 'S', "colon before CR is structural");
}

// Place `body` after "k:" + padding so that body starts at every offset around
// the 64-byte boundaries and check the annotation of the body only.
void sweep_body(std::string_view body, const std::string& want_body,
                std::string_view name) {
  for (std::size_t pad = 1; pad <= 200; ++pad) {
    const std::string input = "k:" + rep(pad, ' ') + std::string(body);
    const std::string a = ann(input);
    const std::size_t base = 2 + pad;
    if (a.substr(base) != want_body || a[1] != 'S') {
      ++g_failures;
      std::println(
          stderr,
          "FAIL sweep '{}' with body at offset {}\n  got : [{}]\n  want: [{}]",
          name, base, a.substr(base), want_body);
      return;
    }
    ++g_checks;
  }
}

void test_boundary_sweeps() {
  sweep_body("\"a # b\" # c", rep(7, 'Q') + " CCC", "double");
  sweep_body("'it''s # x' # c", rep(11, 'Q') + " CCC", "doubled single");
  sweep_body("\"a\\\" # b\" # c", rep(9, 'Q') + " CCC", "escaped dquote");
  sweep_body("\"a\\\\\" # c", rep(5, 'Q') + " CCC", "even backslashes close");
  sweep_body("'' # c", "QQ CCC", "empty single");
  sweep_body("\"\" # c", "QQ CCC", "empty double");
  sweep_body("'''a''' # c", rep(7, 'Q') + " CCC",
             "escaped quotes at both ends");

  for (std::size_t o = 0; o <= 200; ++o) {
    const std::string key = rep(o, 'k');
    check(ann(key + ": v")[o] == 'S', "colon + blank across boundary");
    check(ann(key + ":")[o] == 'S', "colon at EOF");
    check(ann(key + ":\n")[o] == 'S', "colon + newline");
    check(ann(key + ":x")[o] == '?', "colon glued to token");

    const std::string h1 = ann(key + " # c");
    check(h1[o + 1] == 'C' && h1[o] == ' ', "hash after blank across boundary");
    if (o > 0)
      check(ann(key + "#c")[o] == '?',
            "glued hash stays ambiguous");  // o == 0 is a line start
    check(ann(key + "\n# c")[o + 1] == 'C',
          "hash at line start across boundary");

    const std::string in = key + ": |\n  x # y\nz: 1 # c\n";
    const std::string a = ann(in);
    check(a[in.find("# y")] == 'O', "hash in block body opaque");
    check(a[in.find("# c")] == 'C', "comment after block body");
    check(a[in.find('|')] == 'S', "header char");
  }
}

int main() {
  test_spec_examples();
  test_block_scalars();
  test_unterminated();
  test_tiny_inputs();
  test_boundary_sweeps();
  std::println("{} checks, {} failures", g_checks, g_failures);
  return g_failures == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}