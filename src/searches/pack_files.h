#ifndef FOREVERTAS_SEARCHES_PACK_FILES_H
#define FOREVERTAS_SEARCHES_PACK_FILES_H

#include <forevervalidator/validation.h>

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace forevertas {

// A worker lent from a Windows window runs in a sandbox that may not open the
// game's folder (its permissions are the computer's): the window hands it the
// Packs folder's files already open, one "name|handle" a line in this
// variable.
inline constexpr char kHandedPacksVariable[] = "FOREVERTAS_LEND_PACKS";

struct HandedPackFile {
    std::string name;   // as in the folder: "Stadium.pak", "packlist.dat"
    std::uint64_t size = 0u;
    std::uintptr_t handle = 0u;
};

// The files this process was handed (none: it reads its Packs folder).
const std::vector<HandedPackFile> &HandedPackFiles();

// count bytes of a handed file from offset (false: they could not be read).
bool ReadHandedPackFile(const HandedPackFile &file, std::uint64_t offset, void *bytes, std::size_t count);

// The game's packs a search reads: the files this process was handed, or
// else the Packs folder.
forevervalidator::Result<forevervalidator::AssetSource> OpenSearchPacks(const std::string &packDirectory);

}  // namespace forevertas

#endif
