// Measures run codes on replays: the code of each replay's own inputs, its
// size in bytes and characters and the bits of each part.
//
//   share-code-lab sizes <Packs> <replay>...   one TSV row per replay
//   share-code-lab text <Packs> <replay>       the run code itself

#include "mutations/replay_input_script.h"
#include "share/share_run.h"

#include <forevervalidator/experimental/challenge_content.h>

#include <cstdio>
#include <cstring>
#include <exception>
#include <string>
#include <vector>

namespace {

using namespace forevertas;
using namespace forevertas::share;

MadeRunCode Make(const std::string &packs, const std::string &replay) {
    const std::string script = ExtractReplayInputScript(packs, replay);
    // Long enough for any replay of the corpus to finish.
    return MakeRunCode({packs, replay, std::nullopt}, script, 30u * 60u * 1000u);
}

int Sizes(const std::string &packs, const std::vector<std::string> &replays) {
    std::printf("file\tblocks\tinputs\tbytes\tchars\tfinished\tfinishMs\theader\tmap\tnames\tpositions"
                "\tdirections\tflags\tinputs\tresult\n");
    for (const std::string &replay : replays) {
        const char *slash = std::strrchr(replay.c_str(), '/');
        const char *name = slash != nullptr ? slash + 1 : replay.c_str();
        try {
            const MadeRunCode made = Make(packs, replay);
            if (!made.error.empty()) {
                std::printf("%s\tERROR\t%s\n", name, made.error.c_str());
                continue;
            }
            RunCodeCost cost;
            const std::vector<std::uint8_t> payload = EncodeRunPayload(made.run, &cost);
            std::printf("%s\t%zu\t%zu\t%zu\t%zu\t%d\t%u", name, made.run.map.blocks.size(),
                        made.run.inputs.size(), payload.size(), ShareTextCharacterCount(made.text),
                        made.run.result.finished ? 1 : 0, made.run.result.timeMs);
            for (const double bits : {cost.headerBits, cost.mapBits, cost.blockNameBits,
                                      cost.blockPositionBits, cost.blockDirectionBits,
                                      cost.blockFlagsBits, cost.inputBits, cost.resultBits}) {
                std::printf("\t%.1f", bits / 8.0);
            }
            std::printf("\n");
        } catch (const std::exception &error) {
            std::printf("%s\tERROR\t%s\n", name, error.what());
        }
        std::fflush(stdout);
    }
    return 0;
}

}  // namespace

int main(int argc, char **argv) {
    const std::vector<std::string> args(argv + 1, argv + argc);
    if (args.size() >= 3u && args[0] == "sizes") return Sizes(args[1], {args.begin() + 2, args.end()});
    if (args.size() == 3u && args[0] == "text") {
        const MadeRunCode made = Make(args[1], args[2]);
        if (!made.error.empty()) {
            std::fprintf(stderr, "%s\n", made.error.c_str());
            return 1;
        }
        std::printf("%s\n", made.text.c_str());
        return 0;
    }
    std::fprintf(stderr, "usage: see the top of share_code_lab.cpp\n");
    return 2;
}
