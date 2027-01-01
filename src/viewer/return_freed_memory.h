#ifndef FOREVERTAS_VIEWER_RETURN_FREED_MEMORY_H
#define FOREVERTAS_VIEWER_RETURN_FREED_MEMORY_H

namespace forevertas::viewer {

// Gives memory freed by map loads (the previous map, the loads' working
// copies) back to the system: glibc otherwise keeps hundreds of MB of it, and
// more with each map. Once, a second after the last call, and only when no
// view loads a map any more (what a load still running frees would stay). On
// a thread of its own: it takes a tenth of a second or more. GUI thread.
// Nothing to do with another C library.
void ReturnFreedMemoryAfterLoads();

// How many times it was given back (for tests).
int FreedMemoryReturns();

}  // namespace forevertas::viewer

#endif
