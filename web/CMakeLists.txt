# GlobeView in a web page (mapglobe::web), without Qt: WebGL 2, the page's fetch, events and
# 2D canvas. Emscripten only. A program links mapglobe::web and gets the JavaScript too.

add_library(mapglobe_web STATIC
    "${PROJECT_SOURCE_DIR}/src/web/base_layer.c"
    "${PROJECT_SOURCE_DIR}/src/web/base_layer.h"
    "${PROJECT_SOURCE_DIR}/src/web/globe_web_host.cpp"
    "${PROJECT_SOURCE_DIR}/src/web/globe_web_js.hpp"
    "${PROJECT_SOURCE_DIR}/src/web/globe_web_view.cpp"
    "${PROJECT_SOURCE_DIR}/include/mapglobe/web/globe_web_host.hpp"
    "${PROJECT_SOURCE_DIR}/include/mapglobe/web/globe_web_view.hpp")
add_library(mapglobe::web ALIAS mapglobe_web)
set_target_properties(mapglobe_web PROPERTIES EXPORT_NAME web)
target_include_directories(mapglobe_web PRIVATE "${PROJECT_SOURCE_DIR}/src")
target_link_libraries(mapglobe_web PUBLIC mapglobe_core mapglobe_gles)
mapglobe_target_options(mapglobe_web)
# The base layer's coarsest level, compiled in (C23's #embed)
set_source_files_properties("${PROJECT_SOURCE_DIR}/src/web/base_layer.c" PROPERTIES
    COMPILE_OPTIONS "-std=c23;--embed-dir=${PROJECT_SOURCE_DIR}/data"
    OBJECT_DEPENDS "${PROJECT_SOURCE_DIR}/data/basemaps.json;${PROJECT_SOURCE_DIR}/data/heights.json")
set(MAPGLOBE_WEB_JS "${PROJECT_SOURCE_DIR}/src/web/globe_web.js")
target_link_options(mapglobe_web INTERFACE "SHELL:--js-library \"${MAPGLOBE_WEB_JS}\""
    -sALLOW_MEMORY_GROWTH=1)
set_property(TARGET mapglobe_web APPEND PROPERTY INTERFACE_LINK_DEPENDS "${MAPGLOBE_WEB_JS}")

# The page of the Python package's globe (mapglobe.Globe): <build>/web/page
add_executable(mapglobe_page "${CMAKE_CURRENT_SOURCE_DIR}/page/main.cpp")
target_link_libraries(mapglobe_page PRIVATE mapglobe_web)
mapglobe_target_options(mapglobe_page)
target_link_options(mapglobe_page PRIVATE --no-entry -sENVIRONMENT=web -sMODULARIZE -sEXPORT_ES6
    -sEXPORTED_RUNTIME_METHODS=ccall,HEAPU8 -sEXPORTED_FUNCTIONS=_malloc,_free)
set_target_properties(mapglobe_page PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/page")
foreach(file index.html globe_controls.js globe_page.js notebook_cell.js)
    add_custom_command(OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/page/${file}"
        COMMAND "${CMAKE_COMMAND}" -E copy "${CMAKE_CURRENT_SOURCE_DIR}/page/${file}"
                "${CMAKE_CURRENT_BINARY_DIR}/page/${file}"
        DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/page/${file}" VERBATIM)
    list(APPEND page_files "${CMAKE_CURRENT_BINARY_DIR}/page/${file}")
endforeach()
add_custom_target(mapglobe_page_files ALL DEPENDS ${page_files})

# The demo page, with its data beside it
if(MAPGLOBE_BUILD_PROGRAMS)
    add_executable(mapglobe_web_demo "${PROJECT_SOURCE_DIR}/demo/web/main.cpp")
    target_link_libraries(mapglobe_web_demo PRIVATE mapglobe_web)
    target_include_directories(mapglobe_web_demo PRIVATE "${PROJECT_SOURCE_DIR}/tools")
    mapglobe_target_options(mapglobe_web_demo)
    target_link_options(mapglobe_web_demo PRIVATE -sENVIRONMENT=web -sEXPORTED_RUNTIME_METHODS=ccall)
    add_custom_command(TARGET mapglobe_web_demo POST_BUILD
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different
                "${PROJECT_SOURCE_DIR}/demo/web/index.html" "$<TARGET_FILE_DIR:mapglobe_web_demo>"
        COMMAND "${CMAKE_COMMAND}" -E make_directory "$<TARGET_FILE_DIR:mapglobe_web_demo>/data"
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different
                "${PROJECT_SOURCE_DIR}/data/ne_50m_coastline.bin"
                "${PROJECT_SOURCE_DIR}/data/bsc5_stars.csv"
                "${PROJECT_SOURCE_DIR}/data/egm2008-5.png"
                "$<TARGET_FILE_DIR:mapglobe_web_demo>/data"
        COMMAND "${CMAKE_COMMAND}" -E copy_directory_if_different
                "${PROJECT_SOURCE_DIR}/data/natural_earth"
                "$<TARGET_FILE_DIR:mapglobe_web_demo>/data/natural_earth")
    # A changed page is copied too
    set_property(TARGET mapglobe_web_demo APPEND PROPERTY LINK_DEPENDS
        "${PROJECT_SOURCE_DIR}/demo/web/index.html")
endif()
