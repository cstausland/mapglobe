// Which SQLite the tile store uses, in both Python modules (_sqlite_library.py).

#include "helpers.hpp"

#include <sqlite3.h>
#ifndef _WIN32
#include <dlfcn.h>
#endif

#include <cstring>
#include <string>

namespace mapglobe_python {

void bind_sqlite_info(py::module_& m) {
    // "bundled" (built into each module), "shared" (the bundled SQLite as a library of its
    // own, which both modules use) or "python" (the shared library Python's sqlite3 uses)
    m.attr("SQLITE") = MAPGLOBE_SQLITE_MODE;
    m.def(
        "sqlite_library",
        [] {
#ifdef _WIN32
            return std::string();
#else
            // The file that holds the SQLite functions the tile store calls
            const auto function = &sqlite3_libversion;
            void* address = nullptr;
            static_assert(sizeof(function) == sizeof(address));
            std::memcpy(&address, &function, sizeof(address));
            Dl_info info{};
            if (dladdr(address, &info) == 0 || info.dli_fname == nullptr) {
                return std::string();
            }
            return std::string(info.dli_fname);
#endif
        },
        "The file of the SQLite library the tile store uses (Linux and macOS; \"\" on "
        "Windows): the module's own file when SQLite is built in.");
    m.def(
        "sqlite_version", [] { return std::string(sqlite3_libversion()); },
        "The version of the SQLite the tile store uses.");
}

} // namespace mapglobe_python
