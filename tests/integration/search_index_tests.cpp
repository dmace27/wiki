#include "kc/search/search_index.hpp"
#include "kc/domain/markdown.hpp"
#include "kc/storage/database.hpp"
#include "kc/storage/migration_runner.hpp"
#include "kc/storage/project_initializer.hpp"
#include "../test_support.hpp"

#include <catch2/catch_test_macros.hpp>

#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

namespace {

kc::storage::InitOptions init_options(const std::filesystem::path& root) {
  return {.project_root = root,
          .vault_path = "vault",
          .migration_directory = KC_TEST_MIGRATIONS_DIR};
}

/// Seed applied-article state directly so these focused tests can exercise
/// ranking and literal query handling independently of the workflow test.
void seed_article(kc::storage::Database& database) {
  database.execute(
      "INSERT INTO articles(article_id, title, slug, vault_path, created_at, "
      "updated_at) VALUES "
      "('art_01J00000000000000000000000', 'Markov Chains', "
      "'markov-chains', 'vault/Markov Chains.md', "
      "'2026-01-01T00:00:00Z', '2026-01-01T00:00:00Z'), "
      "('art_01J00000000000000000000001', 'Stochastic Processes', "
      "'stochastic-processes', 'vault/Stochastic Processes.md', "
      "'2026-01-01T00:00:00Z', '2026-01-01T00:00:00Z');");
  database.execute(
      "INSERT INTO article_fts(article_id, title, aliases, body) VALUES "
      "('art_01J00000000000000000000000', 'Markov Chains', "
      "'Markov chain', 'A process moves between states.'), "
      "('art_01J00000000000000000000001', 'Stochastic Processes', '', "
      "'This survey mentions Markov chains in a larger family.');");
}

}  // namespace

TEST_CASE("SQLite FTS search returns concept title and vault path") {
  kc::test::TemporaryDirectory temporary;
  const auto project_root = temporary.path() / "project";
  const auto initialized =
      kc::storage::initialize_project(init_options(project_root));
  kc::storage::Database database(initialized.state_path);
  seed_article(database);

  kc::search::SearchIndex index(project_root);
  const auto results = index.search("markov chains");

  REQUIRE(results.size() == 2U);
  CHECK(results.front().title == "Markov Chains");
  CHECK(results.front().vault_path == "vault/Markov Chains.md");
  CHECK_FALSE(results.front().vault_path.is_absolute());
  CHECK_FALSE(results.front().excerpt.empty());
}

TEST_CASE("search treats punctuation as literals and enforces limits") {
  kc::test::TemporaryDirectory temporary;
  const auto project_root = temporary.path() / "project";
  const auto initialized =
      kc::storage::initialize_project(init_options(project_root));
  kc::storage::Database database(initialized.state_path);
  seed_article(database);
  kc::search::SearchIndex index(project_root);

  // Characters that are FTS5 operators in a raw MATCH expression must not
  // cause a syntax error or broaden this user-controlled query.
  const auto literal = index.search("\"markov\" chains*", 1U);
  REQUIRE(literal.size() == 1U);
  CHECK(literal.front().title == "Markov Chains");

  // OR is a literal word here, not an operator that broadens the result.
  CHECK(index.search("markov OR chains").empty());

  CHECK_THROWS_AS(index.search("---"), kc::search::SearchError);
  CHECK_THROWS_AS(index.search("markov", 0U), kc::search::SearchError);
  CHECK_THROWS_AS(index.search("markov", 101U), kc::search::SearchError);
}

TEST_CASE("migration 012 converts raw Markdown index entries to readable body text") {
  kc::test::TemporaryDirectory temporary;
  const auto root = temporary.path() / "project";

  // Start from a project at migration 011, when apply indexed the raw file.
  const auto legacy_migrations = temporary.path() / "legacy-migrations";
  std::filesystem::create_directory(legacy_migrations);
  for (const auto& file : std::filesystem::directory_iterator(KC_TEST_MIGRATIONS_DIR)) {
    if (file.path().filename().string() < "012_") {
      std::filesystem::copy_file(file.path(), legacy_migrations / file.path().filename());
    }
  }
  auto options = init_options(root);
  options.migration_directory = legacy_migrations;
  const auto initialized = kc::storage::initialize_project(options);
  kc::storage::Database database(initialized.state_path);

  // "stat230" appears only in the frontmatter of the legacy entry.
  const std::string raw =
      "---\n"
      "kc_schema: 1\n"
      "article_id: \"art_01J00000000000000000000003\"\n"
      "title: \"Conditional Probability\"\n"
      "aliases:\n  - \"Bayes conditioning\"\n"
      "course: \"STAT230\"\n"
      "---\n\n"
      "# Conditional Probability\n\n"
      "<!-- kc:managed:start id=\"knowledge-compiler\" -->\n\n"
      "## Definition\n\n"
      "It is P\\(A\\|B\\) \\= P\\(A ∩ B\\) \\/ P\\(B\\)\\, for positive denominators\\. "
      "[^pg_01J00000000000000000000000]\n\n"
      "## Sources\n\n"
      "[^pg_01J00000000000000000000000]: [Notes\\.pdf, p. 2](_sources/n.pdf#page=2)\n\n"
      "<!-- kc:managed:end -->\n";
  // An entry already written by the readable indexer must not be converted
  // again: a second pass would turn its literal "[a](b)" into "a".
  const std::string readable = "Stochastic Processes Uses [a](b) literally.";
  database.execute(
      "INSERT INTO articles(article_id, title, slug, vault_path, created_at, updated_at) VALUES "
      "('art_01J00000000000000000000003', 'Conditional Probability', 'conditional-probability', "
      "'vault/Conditional Probability.md', 't', 't'), "
      "('art_01J00000000000000000000004', 'Stochastic Processes', 'stochastic-processes', "
      "'vault/Stochastic Processes.md', 't', 't');");
  const auto quote = [](const std::string& text) {
    std::string quoted = "'";
    for (const auto character : text) {
      quoted += character == '\'' ? std::string("''") : std::string(1, character);
    }
    return quoted + "'";
  };
  database.execute(
      "INSERT INTO article_fts(article_id, title, aliases, body) VALUES "
      "('art_01J00000000000000000000003', 'Conditional Probability', 'Bayes conditioning', " +
      quote(raw) + "), ('art_01J00000000000000000000004', 'Stochastic Processes', '', " +
      quote(readable) + ");");
  const auto article_file = root / "vault" / "Conditional Probability.md";
  {
    std::ofstream output(article_file, std::ios::binary);
    output << raw;
  }
  const auto identity = [&] {
    return database.scalar_text(
        "SELECT group_concat(a.article_id || '|' || a.title || '|' || a.vault_path || '|' || "
        "f.title || '|' || f.aliases, ';') FROM articles a JOIN article_fts f "
        "ON f.article_id = a.article_id");
  };
  const auto identity_before = identity();
  kc::search::SearchIndex before(root);
  REQUIRE(before.search("stat230").size() == 1U);  // The defect being fixed.

  kc::storage::MigrationRunner upgrade(database, KC_TEST_MIGRATIONS_DIR);
  CHECK(upgrade.apply_all().applied_versions == std::vector<int>{12});
  const auto upgraded = database.scalar_text(
      "SELECT body FROM article_fts WHERE article_id = 'art_01J00000000000000000000003'");
  CHECK(upgraded == kc::domain::searchable_text(raw));
  CHECK(upgraded ==
        "Conditional Probability Definition It is P(A|B) = P(A ∩ B) / P(B), "
        "for positive denominators. Sources");
  CHECK(database.scalar_text("SELECT body FROM article_fts WHERE article_id = "
                             "'art_01J00000000000000000000004'") == readable);
  CHECK(identity() == identity_before);
  std::ifstream reread(article_file, std::ios::binary);
  CHECK(std::string(std::istreambuf_iterator<char>(reread), {}) == raw);

  kc::search::SearchIndex index(root);
  CHECK(index.search("stat230").empty());
  CHECK(index.search("kc_schema").empty());
  CHECK(index.search("knowledge compiler").empty());
  for (const auto* query : {"Conditional Probability", "bayes conditioning", "denominators"}) {
    CAPTURE(query);
    const auto results = index.search(query);
    REQUIRE(results.size() == 1U);
    CHECK(results.front().title == "Conditional Probability");
    CHECK(results.front().vault_path == "vault/Conditional Probability.md");
    CHECK(results.front().excerpt.find('\\') == std::string::npos);
    CHECK(results.front().excerpt.find("---") == std::string::npos);
  }
  CHECK(index.search("literally").size() == 1U);

  // Running the upgrade again changes nothing.
  CHECK(upgrade.apply_all().applied_versions.empty());
  CHECK(database.scalar_text("SELECT body FROM article_fts WHERE article_id = "
                             "'art_01J00000000000000000000003'") == upgraded);
}
