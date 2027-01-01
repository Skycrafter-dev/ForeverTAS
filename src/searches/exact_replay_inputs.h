#ifndef FOREVERTAS_EXACT_REPLAY_INPUTS_H
#define FOREVERTAS_EXACT_REPLAY_INPUTS_H

#include "searches/search_runner.h"

namespace forevertas {

// For a negotiated device result, directly replay concrete native events.
// Text export is for users and may omit metadata or canonicalize controls.
SearchResult ReplayExactSearchInputs(const SearchRequest &request,
                                    const std::vector<SandboxInputEvent> &inputs,
                                    SearchRunControl control);

} // namespace forevertas

#endif
