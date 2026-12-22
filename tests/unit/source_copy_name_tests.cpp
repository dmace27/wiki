#include "kc/domain/path.hpp"
#include "kc/vault/source_copies.hpp"
#include "../test_support.hpp"

#include <catch2/catch_test_macros.hpp>

#include <filesystem>
#include <fstream>
#include <string>

namespace {
const std::string sha(64, 'a');
std::string readable(const std::string& display, const std::filesystem::path& extension = ".pdf") {
  return kc::domain::path_to_utf8(kc::vault::readable_source_copy_name(display, sha, extension));
}
}  // namespace

TEST_CASE("readable source copy names are safe, short, and keep the hash", "[source-copies]") {
  CHECK(readable("Lecture Notes.pdf") == "Lecture Notes (aaaaaaaaaaaa).pdf");
  CHECK(readable("Notes.PDF") == "Notes (aaaaaaaaaaaa).pdf");
  CHECK(readable("Week 8: Markov #2 [draft]?.pdf") == "Week 8 Markov 2 draft (aaaaaaaaaaaa).pdf");
  CHECK(readable("a/b\\c|d^e%f*g\"h<i>j") == "a b c d e f g h i j (aaaaaaaaaaaa).pdf");
  CHECK(readable("  line\none\t\ttwo  ") == "line one two (aaaaaaaaaaaa).pdf");
  CHECK(readable(".hidden.pdf") == "hidden (aaaaaaaaaaaa).pdf");
  CHECK(readable("...") == "source (aaaaaaaaaaaa).pdf");
  CHECK(readable("") == "source (aaaaaaaaaaaa).pdf");
  CHECK(readable("資料 (notes).md", ".md") == "資料 (notes) (aaaaaaaaaaaa).md");

  // Long names stop at 80 bytes without splitting a UTF-8 character.
  std::string long_name;
  for (int index = 0; index < 40; ++index) long_name += "é";  // 2 bytes each
  long_name += "x";
  const auto name = readable(long_name);
  CHECK(name == std::string(long_name.substr(0, 80)) + " (aaaaaaaaaaaa).pdf");
  const auto odd = readable("x" + long_name);
  CHECK(odd == "x" + long_name.substr(0, 78) + " (aaaaaaaaaaaa).pdf");

  // Different bytes give different names; the same bytes the same name.
  CHECK(kc::vault::readable_source_copy_name("n", std::string(64, 'b'), ".pdf") !=
        kc::vault::readable_source_copy_name("n", sha, ".pdf"));
}

TEST_CASE("source copy extensions and legacy names match earlier releases", "[source-copies]") {
  using kc::domain::SourceKind;
  CHECK(kc::vault::source_copy_extension("notes.PDF", SourceKind::pdf) == ".PDF");
  CHECK(kc::vault::source_copy_extension("notes", SourceKind::pdf) == ".pdf");
  CHECK(kc::vault::source_copy_extension("notes", SourceKind::markdown) == ".md");
  CHECK(kc::vault::source_copy_extension("notes", SourceKind::text) == ".txt");
  CHECK(kc::vault::legacy_source_copy_name({"src_1"}, {"ver_2"}, ".pdf") == "src_1-ver_2.pdf");
}

TEST_CASE("an existing legacy copy is preferred over a readable name", "[source-copies]") {
  kc::test::TemporaryDirectory temporary;
  const auto vault = temporary.path() / "vault";
  std::filesystem::create_directories(vault / "_sources");
  const kc::domain::VaultConfig config;
  CHECK(kc::vault::choose_source_copy_path(vault, config, "old.pdf", "new.pdf") == "_sources/new.pdf");
  std::ofstream(vault / "_sources/old.pdf") << "bytes";
  CHECK(kc::vault::choose_source_copy_path(vault, config, "old.pdf", "new.pdf") == "_sources/old.pdf");
}
