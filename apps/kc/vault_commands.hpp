#pragma once

#include <filesystem>

namespace kc::cli {

/// `kc vault check`: print the integrity report. Returns exit 0 when there are
/// no errors and 5 otherwise. VaultError and other failures propagate.
[[nodiscard]] int run_vault_check(const std::filesystem::path& project, bool json_output,
                                  bool quiet);

/// `kc vault reindex`: rebuild search entries and record moved articles.
/// Returns exit 0 when every article was reindexed and 5 when any was skipped.
[[nodiscard]] int run_vault_reindex(const std::filesystem::path& project, bool json_output,
                                    bool quiet);

}  // namespace kc::cli
