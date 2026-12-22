#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace kc::domain {

  template <typename Tag>
  struct Id {
    /// The persisted text, including its prefix (for example `pg_` for a page).
    std::string value;

    /// Provides equality and ordering comparisons based on `value`.
    auto operator<=>(const Id&) const = default;
};

struct ProjectIdTag;
struct SourceIdTag;
struct SourceVersionIdTag;
struct PageIdTag;
struct ArticleIdTag;
struct ProposalIdTag;
struct RunIdTag;

using ProjectId = Id<ProjectIdTag>;
using SourceId = Id<SourceIdTag>;
using SourceVersionId = Id<SourceVersionIdTag>;
using PageId = Id<PageIdTag>;
using ArticleId = Id<ArticleIdTag>;
using ProposalId = Id<ProposalIdTag>;
using RunId = Id<RunIdTag>;

using Timestamp = std::string;
using Sha256 = std::string;

enum class SourceKind { pdf, markdown, text };
/// `failed` means text may be missing. `blank` means the page has nothing on it,
/// so it needs no review and cannot be evidence.
enum class TextStatus { native, ocr_unreviewed, reviewed, failed, blank };
enum class ExtractionMethod { unknown, native, ocr };
enum class ExtractionStatus { running, completed, failed };
enum class ModelRunStatus { completed, invalid_response, failed };
enum class ProposalOperation { create_article, update_article };
enum class ProposalStatus { pending, approved, rejected, applied, superseded };
enum class SectionKey { working_explanation, key_ideas, example, related_concepts };
enum class BlockKind { paragraph, bullet };

struct ProjectPaths {
  std::filesystem::path sources{"sources"};
  std::filesystem::path vault{"vault"};
  std::filesystem::path state{".knowledge-compiler/state.sqlite"};
  std::filesystem::path cache{".knowledge-compiler"};

  auto operator<=>(const ProjectPaths&) const = default;
};

struct VaultConfig {
  std::filesystem::path source_directory{"_sources"};
  std::string generated_section_id{"knowledge-compiler"};

  auto operator<=>(const VaultConfig&) const = default;
};

/// Local vision model that suggests transcriptions of handwritten pages. It
/// is separate from the compile model, which only has to handle text.
inline constexpr std::string_view default_ollama_vision_model = "qwen3.8:27b";

struct OllamaConfig {
  std::string base_url{"http://127.0.0.1:11434"};
  /// Text model used by `kc compile`.
  std::string model{"gemma3:12b"};
  std::uint32_t timeout_seconds{300};
  /// Vision model used by `kc review extraction --suggest-dir`. Optional in
  /// `kc.json`, so projects made before the key existed keep this default.
  std::string vision_model{default_ollama_vision_model};

  auto operator<=>(const OllamaConfig&) const = default;
};

struct LlmConfig {
  std::string default_provider{"ollama"};
  OllamaConfig ollama;

  auto operator<=>(const LlmConfig&) const = default;
};

struct OcrConfig {
  std::string default_provider{"tesseract"};
  std::string language{"eng"};

  auto operator<=>(const OcrConfig&) const = default;
};

struct ProviderConfig {
  LlmConfig llm;
  OcrConfig ocr;

  auto operator<=>(const ProviderConfig&) const = default;
};

struct ProjectConfig {
  std::uint32_t schema_version{1};
  ProjectId project_id;
  ProjectPaths paths;
  VaultConfig vault;
  ProviderConfig providers;

  auto operator<=>(const ProjectConfig&) const = default;
};

struct Source {
  SourceId source_id;
  std::string display_name;
  SourceKind source_kind{SourceKind::text};
  Timestamp created_at;
  std::optional<Timestamp> archived_at;
  /// Extract every page with handwriting OCR and hold it for review.
  bool handwritten{false};
};

struct SourceVersion {
  SourceVersionId source_version_id;
  SourceId source_id;
  Sha256 sha256;
  std::string original_filename;
  std::filesystem::path stored_path;
  std::string media_type;
  std::uint64_t byte_size{0};
  Timestamp imported_at;
};

struct ExtractedPage {
  PageId page_id;
  SourceVersionId source_version_id;
  std::uint32_t page_number{1};
  std::optional<std::filesystem::path> image_path;
  std::string text;
  TextStatus text_status{TextStatus::failed};
  std::string language{"en"};
  ExtractionMethod extraction_method{ExtractionMethod::unknown};
  /// Explicit policy that survives re-extraction. Review applies to one revision.
  bool require_review{false};
  /// Explicitly bypass embedded text when extracting this PDF page again.
  bool force_ocr{false};
};

struct Citation {
  PageId page_id;
  std::size_t start_char{0};
  std::size_t end_char{0};
  std::string quote;
};

struct ArticleDescriptor {
  std::optional<ArticleId> article_id;
  std::string title;
  std::string slug;
  std::vector<std::string> aliases;
};

struct ProposalBlock {
  BlockKind kind{BlockKind::paragraph};
  std::string text;
  std::vector<Citation> citations;
};

struct ProposalSection {
  SectionKey key{SectionKey::working_explanation};
  std::string heading;
  std::vector<ProposalBlock> blocks;
};

struct RelatedConcept {
  std::string title;
  std::string reason;
  std::vector<Citation> citations;
};

struct ArticleProposal {
  std::uint32_t schema_version{1};
  ProposalOperation operation{ProposalOperation::create_article};
  ArticleDescriptor article;
  std::vector<ProposalSection> sections;
  std::vector<RelatedConcept> related_concepts;
};

struct Article {
  ArticleId article_id;
  std::string title;
  std::string slug;
  std::vector<std::string> aliases;
  std::filesystem::path vault_path;
  std::optional<Sha256> content_sha256;
  Timestamp created_at;
  Timestamp updated_at;
};

struct ValidationIssue {
  std::string path;
  std::string message;
};

struct ValidationResult {
  /// All validation errors found; an empty list means the object is valid.
  std::vector<ValidationIssue> issues;

  /// Reports whether validation found no problems.
  [[nodiscard]] bool valid() const noexcept { return issues.empty(); }
  /// Allows the readable form `if (validation)`.
  explicit operator bool() const noexcept { return valid(); }
};

/// Check domain values against the invariants documented in DATA_CONTRACTS.md.
/// Validation accumulates errors so a caller can show more than one correction
/// to the user at a time.
[[nodiscard]] ValidationResult validate(const ProjectConfig& config);
[[nodiscard]] ValidationResult validate(const ExtractedPage& page);
[[nodiscard]] ValidationResult validate(const Citation& citation);
[[nodiscard]] ValidationResult validate(const ArticleProposal& proposal);

/// Convert enum values to the exact snake_case strings used by JSON and SQLite.
[[nodiscard]] std::string_view to_string(SourceKind value);
[[nodiscard]] std::string_view to_string(TextStatus value);
[[nodiscard]] std::string_view to_string(ExtractionMethod value);
[[nodiscard]] ExtractionMethod parse_extraction_method(std::string_view value);
[[nodiscard]] bool needs_extraction_review(TextStatus status, bool require_review);
[[nodiscard]] std::string_view to_string(ProposalOperation value);
[[nodiscard]] std::string_view to_string(ProposalStatus value);
[[nodiscard]] std::string_view to_string(SectionKey value);
[[nodiscard]] std::string_view to_string(BlockKind value);

}  // namespace kc::domain
