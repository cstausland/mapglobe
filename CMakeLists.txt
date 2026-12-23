# MapGlobe, a 3D globe for Qt, C++ and Python (README.md).

cmake_minimum_required(VERSION 3.25)

project(mapglobe
    VERSION 0.4.0
    DESCRIPTION "MapGlobe, a 3D globe for Qt, C++ and Python"
    LANGUAGES C CXX)

option(MAPGLOBE_BUILD_TESTS "Build the tests" ${PROJECT_IS_TOP_LEVEL})
option(MAPGLOBE_BUILD_QT "Build the Qt layer (mapglobe::qt), if Qt 6.12 is found" ON)
option(MAPGLOBE_BUILD_PROGRAMS "Build the demo and the snapshot tool (with the Qt layer)" ${PROJECT_IS_TOP_LEVEL})
set(MAPGLOBE_QT_DIR "" CACHE PATH "Qt 6.12 for this compiler (added to CMAKE_PREFIX_PATH)")
option(MAPGLOBE_BUILD_WEB "Build the globe view for a web page, without Qt (mapglobe::web; Emscripten)" OFF)
option(MAPGLOBE_BUILD_PYTHON "Build the Python package mapglobe (mapglobe.qt with the Qt layer)" OFF)
option(MAPGLOBE_PYTHON_REQUIRE_QT "Stop when mapglobe.qt cannot be built (the wheels)" OFF)
option(MAPGLOBE_PYTHON_REQUIRE_PAGE "Stop when the page of mapglobe.Globe is not there (the wheels)" OFF)
set(MAPGLOBE_PAGE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/bindings/python/page" CACHE PATH
    "The built page of mapglobe.Globe (the web preset's web/page), for the Python package")
option(MAPGLOBE_WARNINGS_AS_ERRORS "Treat compiler warnings as errors" OFF)
# Which SQLite the tile store uses (third_party/CMakeLists.txt): bundled (the amalgamation,
# built in), shared (the amalgamation as a library of its own, which the Python package's
# two modules share on Linux and macOS), python (the shared library Python's sqlite3 uses),
# or auto: shared when the Python package is built on Linux or macOS, else bundled
set(MAPGLOBE_SQLITE "auto" CACHE STRING
    "SQLite for the tile store: auto, bundled, shared or python (the library Python's sqlite3 uses)")
set_property(CACHE MAPGLOBE_SQLITE PROPERTY STRINGS auto bundled shared python)

include(GNUInstallDirs)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_C_STANDARD 99)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

if(EMSCRIPTEN)
    # The core throws, so exceptions are on: WebAssembly exceptions for the core alone, and
    # with Qt the kind its package was built with (Qt 6.12's prebuilt WebAssembly build has
    # JavaScript exceptions, and setjmp/longjmp to match).
    set(MAPGLOBE_WASM_EXCEPTIONS "wasm" CACHE STRING "wasm (-fwasm-exceptions) or js (-fexceptions)")
    if(MAPGLOBE_WASM_EXCEPTIONS STREQUAL "js")
        add_compile_options(-fexceptions)
        add_link_options(-fexceptions)
    else()
        add_compile_options(-fwasm-exceptions)
        add_link_options(-fwasm-exceptions)
    endif()
endif()

include(cmake/MapGlobeOptions.cmake)

# MAPGLOBE_SQLITE_USED: bundled, shared or python (MAPGLOBE_SQLITE with auto decided)
set(MAPGLOBE_SQLITE_USED "${MAPGLOBE_SQLITE}")
if(MAPGLOBE_SQLITE_USED STREQUAL "auto")
    if(MAPGLOBE_BUILD_PYTHON AND NOT WIN32 AND NOT EMSCRIPTEN)
        set(MAPGLOBE_SQLITE_USED shared)
    else()
        set(MAPGLOBE_SQLITE_USED bundled)
    endif()
endif()
if(NOT MAPGLOBE_SQLITE_USED MATCHES "^(bundled|shared|python)$")
    message(FATAL_ERROR "MAPGLOBE_SQLITE must be auto, bundled, shared or python, not "
                        "\"${MAPGLOBE_SQLITE}\"")
endif()
if(NOT MAPGLOBE_SQLITE_USED STREQUAL "bundled" AND (WIN32 OR EMSCRIPTEN))
    message(FATAL_ERROR "MAPGLOBE_SQLITE=${MAPGLOBE_SQLITE_USED} is for Linux and macOS: on "
                        "Windows each copy of SQLite is safe beside the others "
                        "(docs/tile-store.md, section 5)")
endif()

add_subdirectory(third_party)

# The core: no Qt, no GPU.
file(GLOB_RECURSE MAPGLOBE_CORE_SOURCES CONFIGURE_DEPENDS "${PROJECT_SOURCE_DIR}/src/core/*.cpp")
file(GLOB_RECURSE MAPGLOBE_CORE_HEADERS CONFIGURE_DEPENDS
    "${PROJECT_SOURCE_DIR}/include/mapglobe/core/*.hpp")
add_library(mapglobe_core STATIC ${MAPGLOBE_CORE_SOURCES} ${MAPGLOBE_CORE_HEADERS})
add_library(mapglobe::core ALIAS mapglobe_core)
set_target_properties(mapglobe_core PROPERTIES EXPORT_NAME core POSITION_INDEPENDENT_CODE ON)
target_compile_features(mapglobe_core PUBLIC cxx_std_20)
target_include_directories(mapglobe_core
    PUBLIC "$<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/include>"
           "$<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>"
    PRIVATE "${PROJECT_SOURCE_DIR}/src")
target_link_libraries(mapglobe_core PUBLIC mapglobe_json
    PRIVATE mapglobe_cgltf mapglobe_clipper2 mapglobe_earcut mapglobe_geodesic mapglobe_lodepng
            mapglobe_sqlite)
mapglobe_target_options(mapglobe_core)

# The Qt layer: the RenderDevice on QRhi, the Qt Host, GlobeView and GlobeWidget (plan
# section 4.4), with the demo and the snapshot tool.
if(MAPGLOBE_BUILD_QT)
    if(MAPGLOBE_QT_DIR)
        list(APPEND CMAKE_PREFIX_PATH "${MAPGLOBE_QT_DIR}")
    endif()
    # QRhi is Qt's semi-public API: its headers come with Qt6::GuiPrivate.
    set(QT_NO_PRIVATE_MODULE_WARNING ON)
    find_package(Qt6 6.12 QUIET COMPONENTS Core Gui GuiPrivate Widgets Network ShaderTools)
    if(Qt6_FOUND)
        add_subdirectory(qt)
    else()
        message(STATUS "MapGlobe: Qt 6.12 not found, so the core only (set MAPGLOBE_QT_DIR)")
    endif()
endif()

# GlobeView in a web page on WebGL 2, without Qt, and the RenderDevice on OpenGL ES 3.0 it
# draws with.
if(MAPGLOBE_BUILD_WEB)
    if(NOT EMSCRIPTEN)
        message(FATAL_ERROR "MAPGLOBE_BUILD_WEB needs Emscripten (the web preset)")
    endif()
    add_subdirectory(gles)
    add_subdirectory(web)
endif()

# The Python package (pybind11; not in the browser): mapglobe and mapglobe.heights, without
# Qt, and mapglobe.qt, the globe widget, with the Qt layer.
if(MAPGLOBE_BUILD_PYTHON AND NOT EMSCRIPTEN)
    add_subdirectory("${PROJECT_SOURCE_DIR}/bindings/python" "${CMAKE_BINARY_DIR}/bindings_python")
endif()

if(MAPGLOBE_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif()
