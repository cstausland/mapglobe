# Third-party libraries (README.md). They are compiled without MapGlobe's own warning flags.

# nlohmann/json: header only.
add_library(mapglobe_json INTERFACE)
target_include_directories(mapglobe_json SYSTEM INTERFACE
    "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/json/include>"
    "$<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}/mapglobe/third_party>")

# doctest: header only, for the tests.
add_library(mapglobe_doctest INTERFACE)
target_include_directories(mapglobe_doctest SYSTEM INTERFACE
    "${CMAKE_CURRENT_SOURCE_DIR}/doctest/include")

# earcut.hpp: header only.
add_library(mapglobe_earcut INTERFACE)
target_include_directories(mapglobe_earcut SYSTEM INTERFACE
    "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/earcut/include>")

# Clipper2: polygon unions in a plane, for corridors. USINGZ:
# every point carries a number, which MapGlobe uses to find each point's height again.
add_library(mapglobe_clipper2 STATIC
    clipper2/src/clipper.engine.cpp
    clipper2/src/clipper.offset.cpp
    clipper2/src/clipper.rectclip.cpp
    clipper2/src/clipper.triangulation.cpp)
target_include_directories(mapglobe_clipper2 SYSTEM PUBLIC
    "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/clipper2/include>")
target_compile_definitions(mapglobe_clipper2 PUBLIC USINGZ)
target_compile_features(mapglobe_clipper2 PUBLIC cxx_std_17)
set_target_properties(mapglobe_clipper2 PROPERTIES POSITION_INDEPENDENT_CODE ON)
if(MSVC)
    target_compile_options(mapglobe_clipper2 PRIVATE /W0)
else()
    target_compile_options(mapglobe_clipper2 PRIVATE -w)
endif()

# GeographicLib's geodesic routines, plain C.
add_library(mapglobe_geodesic STATIC geodesic/geodesic.c)
target_include_directories(mapglobe_geodesic SYSTEM PUBLIC
    "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/geodesic>")
set_target_properties(mapglobe_geodesic PROPERTIES POSITION_INDEPENDENT_CODE ON C_STANDARD 99)
if(MSVC)
    target_compile_options(mapglobe_geodesic PRIVATE /W0)
else()
    target_compile_options(mapglobe_geodesic PRIVATE -w)
    find_library(MAPGLOBE_MATH_LIBRARY m)
    if(MAPGLOBE_MATH_LIBRARY)
        target_link_libraries(mapglobe_geodesic PRIVATE ${MAPGLOBE_MATH_LIBRARY})
    endif()
endif()

# lodepng: the PNG decoder of the height layer (the geoid grid, and height tiles), in the
# core, so that every Host gives the same heights. No
# file functions: the core reads no files of its own. The encoder stays, for the tests.
# An application may link it too, by the name mapglobe::lodepng, which is kept: it reads and
# writes PNG files of 8 and 16 bits, grey and colour (#include <lodepng.h>).
add_library(mapglobe_lodepng STATIC lodepng/lodepng.cpp)
add_library(mapglobe::lodepng ALIAS mapglobe_lodepng)
target_include_directories(mapglobe_lodepng SYSTEM PUBLIC
    "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/lodepng>")
target_compile_definitions(mapglobe_lodepng PUBLIC LODEPNG_NO_COMPILE_DISK)
set_target_properties(mapglobe_lodepng PROPERTIES POSITION_INDEPENDENT_CODE ON)
if(MSVC)
    target_compile_options(mapglobe_lodepng PRIVATE /W0)
else()
    target_compile_options(mapglobe_lodepng PRIVATE -w)
endif()

# cgltf: glTF 2.0 models read from memory. Its file functions
# are compiled but never called: a model's files come through the Host. Compiled as C++,
# to read numbers whatever the C locale is (cgltf_impl.cpp).
add_library(mapglobe_cgltf STATIC cgltf/cgltf_impl.cpp)
target_include_directories(mapglobe_cgltf SYSTEM PUBLIC
    "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/cgltf>")
set_target_properties(mapglobe_cgltf PROPERTIES POSITION_INDEPENDENT_CODE ON)
if(MSVC)
    target_compile_options(mapglobe_cgltf PRIVATE /W0)
else()
    target_compile_options(mapglobe_cgltf PRIVATE -w)
endif()

# SQLite for the tile store (docs/tile-store.md): MAPGLOBE_SQLITE_USED (../CMakeLists.txt).
#
# On Linux and macOS two copies of SQLite in one process must not open one file, as a
# close in one copy drops the other's locks (POSIX locks belong to the process;
# docs/tile-store.md, section 5). The Python package has two modules that open tile files, so
# there they share one SQLite:
#
# shared: the bundled amalgamation below as a shared library of its own, which both
# modules link (the wheels).
#
# python: the shared SQLite library that Python's sqlite3 uses, for a program that opens
# MapGlobe's tile files with Python's sqlite3 too.
# ../bindings/python/mapglobe/_sqlite_library.py finds the library, and refuses a Python
# whose sqlite3 has SQLite built in, or one older than MapGlobe needs (3.37.0); the modules
# check it again when they are imported. The bundled header is compiled against it:
# SQLite's interface only grows, and the functions MapGlobe calls are in 3.37.0.
if(MAPGLOBE_SQLITE_USED STREQUAL "python")
    find_package(Python 3.10 REQUIRED COMPONENTS Interpreter)
    execute_process(
        COMMAND "${Python_EXECUTABLE}"
                "${PROJECT_SOURCE_DIR}/bindings/python/mapglobe/_sqlite_library.py"
        RESULT_VARIABLE sqlite_result
        OUTPUT_VARIABLE sqlite_output
        ERROR_VARIABLE sqlite_error
        OUTPUT_STRIP_TRAILING_WHITESPACE)
    if(NOT sqlite_result EQUAL 0)
        message(FATAL_ERROR
            "MAPGLOBE_SQLITE=python uses the SQLite library that Python's sqlite3 uses "
            "(docs/tile-store.md, section 5), and "
            "${Python_EXECUTABLE} has no such library:\n${sqlite_output}${sqlite_error}\n"
            "Use a Python whose sqlite3 uses a shared SQLite library, as a Linux "
            "distribution's, Homebrew's and conda's do (python.org's macOS installer and "
            "uv's Pythons have SQLite built in).")
    endif()
    string(REPLACE "\n" ";" sqlite_lines "${sqlite_output}")
    list(GET sqlite_lines 0 MAPGLOBE_SQLITE_LIBRARY)
    list(GET sqlite_lines 1 sqlite_version)
    message(STATUS "MapGlobe: SQLite ${sqlite_version}, Python's: ${MAPGLOBE_SQLITE_LIBRARY}")
    set(MAPGLOBE_SQLITE_LIBRARY "${MAPGLOBE_SQLITE_LIBRARY}" PARENT_SCOPE) # the module's rpath
    add_library(mapglobe_sqlite INTERFACE)
    target_include_directories(mapglobe_sqlite SYSTEM INTERFACE
        "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/sqlite>")
    target_link_libraries(mapglobe_sqlite INTERFACE "${MAPGLOBE_SQLITE_LIBRARY}")
    return() # the rest of this file is the bundled SQLite, which is last
endif()

# bundled: the amalgamation, built in (shared: as a library of its own). The options are
# among those sqlite.org recommends; a connection is never shared between threads
# (THREADSAFE=2), and the browser build has no threads at all.
if(MAPGLOBE_SQLITE_USED STREQUAL "shared")
    add_library(mapglobe_sqlite SHARED sqlite/sqlite3.c)
    set_target_properties(mapglobe_sqlite PROPERTIES OUTPUT_NAME mapglobe_sqlite3)
else()
    add_library(mapglobe_sqlite STATIC sqlite/sqlite3.c)
endif()
target_include_directories(mapglobe_sqlite SYSTEM PUBLIC
    "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/sqlite>")
set_target_properties(mapglobe_sqlite PROPERTIES POSITION_INDEPENDENT_CODE ON C_STANDARD 99)
target_compile_definitions(mapglobe_sqlite PRIVATE
    SQLITE_DQS=0
    SQLITE_DEFAULT_MEMSTATUS=0
    SQLITE_DEFAULT_WAL_SYNCHRONOUS=1
    SQLITE_LIKE_DOESNT_MATCH_BLOBS
    SQLITE_OMIT_DEPRECATED
    SQLITE_OMIT_LOAD_EXTENSION
    SQLITE_OMIT_SHARED_CACHE)
if(EMSCRIPTEN)
    target_compile_definitions(mapglobe_sqlite PRIVATE SQLITE_THREADSAFE=0)
else()
    target_compile_definitions(mapglobe_sqlite PRIVATE SQLITE_THREADSAFE=2)
endif()
if(MSVC)
    target_compile_options(mapglobe_sqlite PRIVATE /W0)
else()
    target_compile_options(mapglobe_sqlite PRIVATE -w)
    if(NOT EMSCRIPTEN)
        find_package(Threads REQUIRED)
        target_link_libraries(mapglobe_sqlite PRIVATE Threads::Threads)
        if(MAPGLOBE_MATH_LIBRARY)
            target_link_libraries(mapglobe_sqlite PRIVATE ${MAPGLOBE_MATH_LIBRARY})
        endif()
    endif()
endif()
