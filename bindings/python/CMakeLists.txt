# The Python package mapglobe (../../pyproject.toml builds its wheels):
# - mapglobe._core: the object items, the outlines, the star catalogue and the height layer
#   (mapglobe.heights), without Qt, with the bundled data beside it (mapglobe/data) and the
#   page of the globe a browser draws (mapglobe/page), which is built apart;
# - mapglobe.qt._qt: GlobeView, for mapglobe.qt's GlobeWidget, when the Qt layer is built.
#   It is built against the Qt that PySide6 has (6.12.x): at run time it uses PySide6's Qt
#   libraries, which mapglobe/qt/__init__.py loads first. The two modules share their
#   types (pybind11 keeps them in one registry).
#
# For development the build puts the package in build/<preset>/python/mapglobe (put
# build/<preset>/python on sys.path).

set(PYBIND11_FINDPYTHON ON)
find_package(Python 3.10 REQUIRED COMPONENTS Interpreter Development.Module)
# pybind11 from the Python environment if it is there, else downloaded.
find_package(pybind11 3 CONFIG QUIET)
if(NOT pybind11_FOUND)
    include(FetchContent)
    FetchContent_Declare(pybind11
        GIT_REPOSITORY https://github.com/pybind/pybind11.git
        GIT_TAG v3.0.1
        GIT_SHALLOW TRUE)
    FetchContent_MakeAvailable(pybind11)
endif()

set(MAPGLOBE_PACKAGE_DIR "${CMAKE_BINARY_DIR}/python/mapglobe")
set(MAPGLOBE_PACKAGE_SOURCE "${CMAKE_CURRENT_SOURCE_DIR}/mapglobe")

# The module's place in the package: its output folder for development, its rpath (the
# shared SQLite, Python's SQLite) and its install folder in the wheel.
function(mapglobe_python_module target folder)
    set_target_properties(${target} PROPERTIES
        LIBRARY_OUTPUT_DIRECTORY "${MAPGLOBE_PACKAGE_DIR}/${folder}$<0:>"
        RUNTIME_OUTPUT_DIRECTORY "${MAPGLOBE_PACKAGE_DIR}/${folder}$<0:>")
    target_compile_definitions(${target} PRIVATE
        MAPGLOBE_SQLITE_MODE="${MAPGLOBE_SQLITE_USED}"
        MAPGLOBE_VERSION="${PROJECT_VERSION}")
    mapglobe_target_options(${target})
    if(MAPGLOBE_SQLITE_USED STREQUAL "shared")
        # The package's own SQLite library, in mapglobe/ (one folder up from mapglobe/qt)
        if(folder STREQUAL "")
            set(up "")
        else()
            set(up "/..")
        endif()
        if(APPLE)
            set_property(TARGET ${target} APPEND PROPERTY INSTALL_RPATH "@loader_path${up}")
        else()
            set_property(TARGET ${target} APPEND PROPERTY INSTALL_RPATH "$ORIGIN${up}")
        endif()
    elseif(MAPGLOBE_SQLITE_USED STREQUAL "python")
        # Python's SQLite library, where it is (a conda environment's lib, Homebrew's):
        # found by the module also when it is imported before sqlite3, though the package
        # imports sqlite3 first
        get_filename_component(sqlite_dir "${MAPGLOBE_SQLITE_LIBRARY}" DIRECTORY)
        set_property(TARGET ${target} APPEND PROPERTY BUILD_RPATH "${sqlite_dir}")
        set_property(TARGET ${target} APPEND PROPERTY INSTALL_RPATH "${sqlite_dir}")
    endif()
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
        # Only the libraries the module calls (Qt's targets name OpenGL's and others)
        target_link_options(${target} PRIVATE "LINKER:--as-needed")
    endif()
    if(folder STREQUAL "")
        set(destination mapglobe)
    else()
        set(destination mapglobe/${folder})
    endif()
    install(TARGETS ${target} LIBRARY DESTINATION ${destination}
                              RUNTIME DESTINATION ${destination})
endfunction()

# The Python files and the data, copied beside the modules and installed with them.
function(mapglobe_python_files target folder)
    set(files ${ARGN})
    if(folder STREQUAL "")
        set(destination mapglobe)
    else()
        set(destination mapglobe/${folder})
    endif()
    add_custom_command(TARGET ${target} POST_BUILD
        COMMAND "${CMAKE_COMMAND}" -E make_directory "${MAPGLOBE_PACKAGE_DIR}/${folder}"
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different ${files} "${MAPGLOBE_PACKAGE_DIR}/${folder}"
        VERBATIM)
    install(FILES ${files} DESTINATION ${destination})
endfunction()

# ----------------------------------------------------------------- mapglobe._core
pybind11_add_module(mapglobe_python_core
    core_module.cpp heights.cpp objects.cpp remote_globe.cpp sqlite_info.cpp tile_file.cpp
    helpers.hpp view_calls.hpp)
set_target_properties(mapglobe_python_core PROPERTIES OUTPUT_NAME _core)
target_link_libraries(mapglobe_python_core PRIVATE mapglobe_core mapglobe_sqlite ${CMAKE_DL_LIBS})
mapglobe_python_module(mapglobe_python_core "")
mapglobe_python_files(mapglobe_python_core ""
    "${MAPGLOBE_PACKAGE_SOURCE}/__init__.py"
    "${MAPGLOBE_PACKAGE_SOURCE}/_calls.py"
    "${MAPGLOBE_PACKAGE_SOURCE}/_cell.py"
    "${MAPGLOBE_PACKAGE_SOURCE}/_channel.py"
    "${MAPGLOBE_PACKAGE_SOURCE}/_kernel.py"
    "${MAPGLOBE_PACKAGE_SOURCE}/_globe.py"
    "${MAPGLOBE_PACKAGE_SOURCE}/_server.py"
    "${MAPGLOBE_PACKAGE_SOURCE}/_sqlite_library.py"
    "${MAPGLOBE_PACKAGE_SOURCE}/_tiles.py"
    "${MAPGLOBE_PACKAGE_SOURCE}/_window.py")
mapglobe_python_files(mapglobe_python_core "heights"
    "${MAPGLOBE_PACKAGE_SOURCE}/heights/__init__.py")
# Also without the Qt layer: it says what is missing
mapglobe_python_files(mapglobe_python_core "qt"
    "${MAPGLOBE_PACKAGE_SOURCE}/qt/__init__.py")
mapglobe_python_files(mapglobe_python_core "data"
    "${PROJECT_SOURCE_DIR}/data/basemaps.json"
    "${PROJECT_SOURCE_DIR}/data/bsc5_stars.csv"
    "${PROJECT_SOURCE_DIR}/data/egm2008-5.png"
    "${PROJECT_SOURCE_DIR}/data/heights.json"
    "${PROJECT_SOURCE_DIR}/data/ne_50m_coastline.bin")
# The base layer's tiles, by level and column
file(GLOB_RECURSE base_tiles RELATIVE "${PROJECT_SOURCE_DIR}/data" CONFIGURE_DEPENDS
     "${PROJECT_SOURCE_DIR}/data/natural_earth/*.jpg")
foreach(tile ${base_tiles})
    get_filename_component(folder "${tile}" DIRECTORY)
    list(APPEND base_folders "${folder}")
endforeach()
list(REMOVE_DUPLICATES base_folders)
foreach(folder ${base_folders})
    file(GLOB tiles "${PROJECT_SOURCE_DIR}/data/${folder}/*.jpg")
    mapglobe_python_files(mapglobe_python_core "data/${folder}" ${tiles})
endforeach()

# The page of mapglobe.Globe, when it has been built (MAPGLOBE_PAGE_DIR)
set(page_files "")
set(page_missing "")
foreach(file index.html globe_controls.js globe_page.js notebook_cell.js mapglobe_page.js
        mapglobe_page.wasm)
    list(APPEND page_files "${MAPGLOBE_PAGE_DIR}/${file}")
    if(NOT EXISTS "${MAPGLOBE_PAGE_DIR}/${file}")
        list(APPEND page_missing "${file}")
    endif()
endforeach()
if(NOT page_missing)
    install(FILES ${page_files} DESTINATION mapglobe/page)
elseif(MAPGLOBE_PYTHON_REQUIRE_PAGE)
    message(FATAL_ERROR "MapGlobe: the page of mapglobe.Globe is not in ${MAPGLOBE_PAGE_DIR} "
                        "(${page_missing}): build it first (docs/building.md)")
else()
    message(STATUS "MapGlobe: no page in ${MAPGLOBE_PAGE_DIR}: installed, mapglobe.Globe cannot "
                   "be shown (docs/building.md)")
endif()

if(MSVC)
    # Microsoft's C++ runtime beside _core, where Windows looks for it first: Python has the C
    # runtime only
    set(CMAKE_INSTALL_SYSTEM_RUNTIME_LIBS_SKIP TRUE)
    include(InstallRequiredSystemLibraries)
    set(runtime ${CMAKE_INSTALL_SYSTEM_RUNTIME_LIBS})
    list(FILTER runtime INCLUDE REGEX "/msvcp140(_2)?\\.dll$")
    list(LENGTH runtime runtime_count)
    if(runtime_count EQUAL 2)
        install(FILES ${runtime} DESTINATION mapglobe)
    elseif(MAPGLOBE_PYTHON_REQUIRE_PAGE)
        message(FATAL_ERROR "MapGlobe: msvcp140.dll and msvcp140_2.dll were not found")
    endif()
endif()

if(MAPGLOBE_SQLITE_USED STREQUAL "shared")
    # Beside _core in the package; on macOS found through @rpath
    set_target_properties(mapglobe_sqlite PROPERTIES
        LIBRARY_OUTPUT_DIRECTORY "${MAPGLOBE_PACKAGE_DIR}"
        INSTALL_NAME_DIR "@rpath")
    install(TARGETS mapglobe_sqlite LIBRARY DESTINATION mapglobe)
endif()

# ----------------------------------------------------------------- mapglobe.qt._qt
if(NOT TARGET mapglobe_qt)
    if(MAPGLOBE_PYTHON_REQUIRE_QT)
        message(FATAL_ERROR "MapGlobe: mapglobe.qt needs the Qt layer, and Qt 6.12 was not "
                            "found (set MAPGLOBE_QT_DIR or CMAKE_PREFIX_PATH)")
    endif()
    message(STATUS "MapGlobe: mapglobe.qt needs the Qt layer; mapglobe and mapglobe.heights only")
    return()
endif()

pybind11_add_module(mapglobe_python_qt qt_module.cpp sqlite_info.cpp helpers.hpp view_calls.hpp)
set_target_properties(mapglobe_python_qt PROPERTIES OUTPUT_NAME _qt)
target_link_libraries(mapglobe_python_qt PRIVATE mapglobe_qt Qt6::GuiPrivate mapglobe_sqlite
                                                 ${CMAKE_DL_LIBS})
mapglobe_python_module(mapglobe_python_qt "qt")
if(NOT WIN32)
    # Qt's libraries in PySide6's folder (site-packages/PySide6/Qt/lib), found also when
    # they were not loaded first
    if(APPLE)
        set_property(TARGET mapglobe_python_qt APPEND PROPERTY INSTALL_RPATH
            "@loader_path/../../PySide6/Qt/lib")
    else()
        set_property(TARGET mapglobe_python_qt APPEND PROPERTY INSTALL_RPATH
            "$ORIGIN/../../PySide6/Qt/lib")
    endif()
endif()
mapglobe_python_files(mapglobe_python_qt "qt"
    "${MAPGLOBE_PACKAGE_SOURCE}/qt/offscreen.py"
    "${MAPGLOBE_PACKAGE_SOURCE}/qt/widget.py")
