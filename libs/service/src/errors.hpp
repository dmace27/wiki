#pragma once

#include <nlohmann/json.hpp>

#include <exception>
#include <stdexcept>
#include <string>
#include <string_view>

namespace kc::service {

/// The codes the app understands; see apps/mac/ENGINE.md.
enum class Code {
  missing_project,
  invalid_project,
  needs_setup,
  not_found,
  changed,
  conflict,
  invalid_input,
  tool_missing,
  model_unavailable,
  internal,
};

[[nodiscard]] std::string_view to_string(Code code);

/// A failure whose message the user can read as it is.
class ServiceError : public std::runtime_error {
 public:
  ServiceError(const Code code, const std::string& message, std::string detail = {})
      : std::runtime_error(message), code_(code), detail_(std::move(detail)) {}

  [[nodiscard]] Code code() const noexcept { return code_; }
  /// The library's own words, for diagnosis only.
  [[nodiscard]] const std::string& detail() const noexcept { return detail_; }

 private:
  Code code_;
  std::string detail_;
};

/// Translate any exception from the libraries. `failure` says what could not
/// be done, such as "The page couldn't be saved.", and is used when the cause
/// has no more helpful words.
[[nodiscard]] ServiceError translate(const std::exception_ptr& error, std::string_view failure);

/// Why an article can't be written or added, in plain words, from the
/// library's own message about it.
[[nodiscard]] std::string explain_article_problem(std::string_view detail);

[[nodiscard]] nlohmann::json error_json(const ServiceError& error);

}  // namespace kc::service
