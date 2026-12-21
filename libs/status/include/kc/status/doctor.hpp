#pragma once

#include "kc/extraction/adapters.hpp"
#include "kc/models/ollama_language_model.hpp"

#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace kc::status {

enum class CheckOutcome { ok, warning, failed, skipped };

/// What a failure means for the exit code: a project problem exits 2, a
/// broken state database 6, and a missing external tool or model 4.
enum class CheckCategory { project, state, external };

/// One named check, its outcome, what was found, and how to fix a problem.
struct DoctorCheck {
  std::string name;
  CheckCategory category{CheckCategory::project};
  CheckOutcome outcome{CheckOutcome::ok};
  std::string detail;
  /// Suggested fix; empty when the check passed.
  std::string hint;
};

struct DoctorReport {
  std::vector<DoctorCheck> checks;

  /// Return 0 unless a check failed, otherwise the highest failure exit code.
  [[nodiscard]] int exit_code() const noexcept;
};

/// External boundaries, replaceable in tests so no real Poppler, OCR engine,
/// or Ollama server is needed. Null members use the production implementations.
struct DoctorProbes {
  std::shared_ptr<extraction::CommandRunner> commands;
  std::shared_ptr<models::HttpClient> http;
};

struct DoctorOptions {
  std::filesystem::path project_root;
  /// Where this build's migrations live, to detect a project needing `kc init`.
  std::optional<std::filesystem::path> migration_directory;
  DoctorProbes probes;
};

/// Run every check and collect results; one failure never hides later checks.
/// Without a usable `kc.json`, tool checks run against the default settings.
[[nodiscard]] DoctorReport run_doctor(const DoctorOptions& options);

[[nodiscard]] std::string_view to_string(CheckOutcome value);

}  // namespace kc::status
