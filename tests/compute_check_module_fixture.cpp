#include "compute/compute_module_api.h"
#include "forevertas_compute_abi.h"

#include <array>
#include <cstdio>
#include <cstdlib>
#include <dlfcn.h>
#include <unistd.h>

namespace {

// Keep a local ABI string. Referencing the inline symbol's address directly
// can make glibc pin this test library as NODELETE via a GNU-unique symbol.
constexpr auto fixtureAbi = [] {
    std::array<char, sizeof(forevertas::kComputeAbi)> result{};
    for (std::size_t n = 0; n < result.size(); ++n) result[n] = forevertas::kComputeAbi[n];
    return result;
}();

void UseLog(std::FILE *) {}
void Status(forevertas::compute::GpuStatus *) {}
void RunSearch(const forevertas::SearchRequest &, const forevertas::SearchRunControl *,
               forevertas::compute::SearchOutcome *) {}

// Unlike Windows, Linux allows removing a .so while it is loaded. Check
// the order explicitly on unload rather than just testing for an empty temp.
__attribute__((destructor)) void ReportUnload() {
    Dl_info image{};
    const bool staged = dladdr(reinterpret_cast<const void *>(&ReportUnload), &image) != 0 &&
            access(image.dli_fname, F_OK) == 0;
    std::fputs(staged ? "fixture unloaded before removal\n" : "fixture unloaded after removal\n", stderr);
}

}  // namespace

extern "C" const forevertas::compute::ModuleApi *ForeverTasComputeModule() {
    static const forevertas::compute::ModuleApi valid{fixtureAbi.data(), "cuda", UseLog, Status, RunSearch};
    static const forevertas::compute::ModuleApi invalid{"not-the-module-abi", "cuda", UseLog, Status, RunSearch};
    return std::getenv("FOREVERTAS_TEST_REJECT_COMPUTE_MODULE") ? &invalid : &valid;
}
