#pragma once

#include "kc/domain/types.hpp"
#include "kc/models/proposal_validator.hpp"

#include <vector>

namespace kc::models {

/// Make a validated proposal's related concepts consistent with the vault.
///
/// The model chooses related concepts from the known concepts in the request,
/// but small models misspell titles, repeat entries, or list the target. This
/// step, which needs no model call, does the following:
///
/// - A related title that names a known concept by its title or an alias, up
///   to case and punctuation, becomes that concept's exact title, so the link
///   resolves to its file. Titles take precedence over aliases. Other titles,
///   and aliases that several concepts share, are kept as unresolved links.
/// - Entries for the target concept itself are removed.
/// - Entries for the same concept are merged; citations are combined and the
///   first nonempty reason is kept.
/// - A known concept that the model left out is added, with an empty reason,
///   when a quote cited by one of the article's blocks names it by its title
///   or by an alias that resolves to it alone. A shared alias, or one equal to
///   another concept's title, never adds a link on its own. Its
///   citations are exactly those quotes, so every link stays grounded.
///   Concepts in `retained` (related concepts an update keeps from the
///   approved article) are not added again.
///
/// Citations are only ever copied from the proposal, so a proposal that
/// passed ProposalValidator::validate_response still passes it afterwards.
void link_known_concepts(domain::ArticleProposal& proposal,
                         const ProposalGenerationRequest& request,
                         const std::vector<domain::RelatedConcept>& retained = {});

}  // namespace kc::models
