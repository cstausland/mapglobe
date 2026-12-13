# The Qt layer (mapglobe::qt), the demo and the snapshot tool.

qt_standard_project_setup()

# The shaders and the bundled data.
set(MAPGLOBE_SHADER_DIR "${PROJECT_SOURCE_DIR}/shaders")
set(MAPGLOBE_DATA_DIR "${PROJECT_SOURCE_DIR}/data")
file(GLOB MAPGLOBE_SHADER_FILES CONFIGURE_DEPENDS
    "${MAPGLOBE_SHADER_DIR}/*.vert" "${MAPGLOBE_SHADER_DIR}/*.frag")
file(GLOB_RECURSE MAPGLOBE_DATA_FILES CONFIGURE_DEPENDS
    "${MAPGLOBE_DATA_DIR}/basemaps.json"
    "${MAPGLOBE_DATA_DIR}/heights.json"
    "${MAPGLOBE_DATA_DIR}/ne_50m_coastline.bin"
    "${MAPGLOBE_DATA_DIR}/bsc5_stars.csv"
    "${MAPGLOBE_DATA_DIR}/natural_earth/*")

file(GLOB MAPGLOBE_QT_SOURCES CONFIGURE_DEPENDS "${PROJECT_SOURCE_DIR}/src/qt/*.cpp")
file(GLOB MAPGLOBE_QT_HEADERS CONFIGURE_DEPENDS "${PROJECT_SOURCE_DIR}/include/mapglobe/qt/*.hpp")
qt_add_library(mapglobe_qt STATIC ${MAPGLOBE_QT_SOURCES} ${MAPGLOBE_QT_HEADERS})
add_library(mapglobe::qt ALIAS mapglobe_qt)
set_target_properties(mapglobe_qt PROPERTIES EXPORT_NAME qt POSITION_INDEPENDENT_CODE ON)
target_link_libraries(mapglobe_qt
    PUBLIC mapglobe_core Qt6::Widgets Qt6::Network
    PRIVATE Qt6::GuiPrivate)
mapglobe_target_options(mapglobe_qt)
# No signals/slots/emit macros: they clash with other headers (Python's object.h has a
# field named slots). The code uses Q_SIGNALS and Q_EMIT.
target_compile_definitions(mapglobe_qt PUBLIC QT_NO_KEYWORDS)
if(MSVC)
    # C4702 (unreachable code) comes from Qt's inline functions (qnumeric.h).
    target_compile_options(mapglobe_qt PUBLIC /wd4702)
endif()

# Baked at build time and compiled in, as are the data (the browser has no files to read).
# The targets: GLSL ES 3.00 (WebGL 2), GLSL 330, HLSL 5.0 and MSL 1.2.
qt_add_shaders(mapglobe_qt "mapglobe_shaders"
    PREFIX "/mapglobe/shaders"
    BASE "${MAPGLOBE_SHADER_DIR}"
    GLSL "300es,330" HLSL 50 MSL 12
    FILES ${MAPGLOBE_SHADER_FILES})
# The shaders' shared includes (*.glsl): qsb lists them in a depfile, which MSBuild misreads
# where the path has spaces, so every shader depends on them here too.
file(GLOB MAPGLOBE_SHADER_INCLUDES CONFIGURE_DEPENDS "${MAPGLOBE_SHADER_DIR}/*.glsl")
foreach(shader IN LISTS MAPGLOBE_SHADER_FILES)
    get_filename_component(shader_name "${shader}" NAME)
    add_custom_command(OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/.qsb/${shader_name}.qsb" APPEND
        DEPENDS ${MAPGLOBE_SHADER_INCLUDES})
endforeach()
qt_add_resources(mapglobe_qt "mapglobe_data"
    PREFIX "/mapglobe/data"
    BASE "${MAPGLOBE_DATA_DIR}"
    FILES ${MAPGLOBE_DATA_FILES})
# The geoid grid (9 MB): on the desktop only, made into an object file directly. The
# browser fetches it instead of carrying it in the .wasm. Qt compiles that object in an
# object library of its own, which must be position-independent too, as mapglobe_qt is:
# the Python package's _qt is a shared module.
if(NOT EMSCRIPTEN)
    set(CMAKE_POSITION_INDEPENDENT_CODE ON)
    qt_add_resources(mapglobe_qt "mapglobe_geoid"
        PREFIX "/mapglobe/data"
        BASE "${MAPGLOBE_DATA_DIR}"
        BIG_RESOURCES
        FILES "${MAPGLOBE_DATA_DIR}/egm2008-5.png")
endif()

# The demo window (also the browser build's program) and the snapshot tool. A project that
# builds MapGlobe inside its own leaves them out.
if(MAPGLOBE_BUILD_PROGRAMS)
    qt_add_executable(mapglobe_demo
        "${PROJECT_SOURCE_DIR}/demo/main.cpp"
        "${PROJECT_SOURCE_DIR}/demo/demo_window.cpp"
        "${PROJECT_SOURCE_DIR}/demo/demo_window.hpp")
    target_include_directories(mapglobe_demo PRIVATE "${PROJECT_SOURCE_DIR}/tools")
    target_link_libraries(mapglobe_demo PRIVATE mapglobe_qt)
    set_target_properties(mapglobe_demo PROPERTIES WIN32_EXECUTABLE ON)
    mapglobe_target_options(mapglobe_demo)
    if(EMSCRIPTEN)
        # The page fetches the geoid's grid from beside it when terrain is turned on
        # (GlobeView::set_geoid_url): served with the .html, .js and .wasm.
        add_custom_command(TARGET mapglobe_demo POST_BUILD
            COMMAND "${CMAKE_COMMAND}" -E copy_if_different
                    "${MAPGLOBE_DATA_DIR}/egm2008-5.png" "$<TARGET_FILE_DIR:mapglobe_demo>")
    endif()

    if(NOT EMSCRIPTEN)
        qt_add_executable(mapglobe_snapshot "${PROJECT_SOURCE_DIR}/tools/snapshot.cpp")
        target_link_libraries(mapglobe_snapshot PRIVATE mapglobe_qt Qt6::GuiPrivate)
        mapglobe_target_options(mapglobe_snapshot)

        # The tile store's tools (docs/tile-store.md, section 6): a console program.
        qt_add_executable(mapglobe_tiles "${PROJECT_SOURCE_DIR}/tools/tiles.cpp")
        target_link_libraries(mapglobe_tiles PRIVATE mapglobe_core Qt6::Core Qt6::Network)
        mapglobe_target_options(mapglobe_tiles)
    endif()

    # Next to the programs, the Qt libraries they need (Windows; deployment for others later).
    if(WIN32 AND TARGET Qt6::windeployqt)
        foreach(program mapglobe_demo mapglobe_snapshot mapglobe_tiles)
            add_custom_command(TARGET ${program} POST_BUILD
                COMMAND Qt6::windeployqt --no-translations --no-system-d3d-compiler
                        --no-opengl-sw --verbose 0 "$<TARGET_FILE:${program}>"
                COMMENT "Deploying Qt next to ${program}")
        endforeach()
    endif()
endif()
