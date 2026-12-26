#pragma once

#include "project.hpp"

#include "kc/compiler/compiler.hpp"

#include <nlohmann/json.hpp>

#include <optional>
#include <vector>

namespace kc::service {

/// The result of the last concept search of a note, kept in the cache so it
/// survives restarts.
struct SavedConcepts {
  compiler::ConceptList list;
  /// False when some pages could not be searched.
  bool complete{false};
  /// Pages excluded at discovery time may have been checked since then.
  bool skipped_pending_pages{false};
};

/// Returns nothing when no list was saved or it is unreadable.
[[nodiscard]] std::optional<SavedConcepts> load_concepts(const Project& project, const domain::SourceId& note);

void save_concepts(const Project& project, const compiler::ConceptDiscoveryResult& result);

/// Each concept as the contract's `Concept`, with its action worked out from
/// the articles and waiting proposals of this moment.
[[nodiscard]] nlohmann::json concepts_json(storage::Database& database,
                                           const std::vector<compiler::ConceptCandidate>& concepts);

}  // namespace kc::service
