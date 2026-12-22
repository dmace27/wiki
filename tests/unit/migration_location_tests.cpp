#include "kc/storage/migration_location.hpp"
#include "../test_support.hpp"

#include <catch2/catch_test_macros.hpp>

#include <filesystem>

// An installed layout (<prefix>/bin/kc beside <prefix>/share/kc/migrations)
// must win over the source tree, so an installed kc never needs the checkout.
TEST_CASE("installed migrations beside bin are preferred over the source tree") {
  kc::test::TemporaryDirectory temporary;
  const auto prefix = temporary.path() / "prefix";
  std::filesystem::create_directories(prefix / "bin");
  std::filesystem::create_directories(prefix / "share" / "kc" / "migrations");
  const auto source = temporary.path() / "source" / "migrations";

  const auto resolved = kc::storage::resolve_migration_directory(
      prefix / "bin" / "kc", "../share/kc/migrations", source);

  CHECK(resolved == (prefix / "share" / "kc" / "migrations").lexically_normal());
}

// A development build has no share/ directory beside it.
TEST_CASE("a development build falls back to the source migrations") {
  kc::test::TemporaryDirectory temporary;
  const auto build = temporary.path() / "build" / "dev" / "apps" / "kc";
  std::filesystem::create_directories(build);
  const auto source = temporary.path() / "source" / "migrations";

  CHECK(kc::storage::resolve_migration_directory(build / "kc", "../share/kc/migrations",
                                                 source) == source);
}

// The test runner itself is a real executable: its resolved path must be
// absolute and exist even when argv[0] is only a bare command name.
TEST_CASE("the running executable path ignores a bare argv[0]") {
  const auto path = kc::storage::running_executable_path("kc");
  CHECK(path.is_absolute());
  CHECK(std::filesystem::is_regular_file(path));
  CHECK(path.filename() != "kc");
}
