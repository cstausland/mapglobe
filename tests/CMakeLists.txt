file(GLOB MAPGLOBE_TEST_SOURCES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/*.cpp")

add_executable(mapglobe_tests ${MAPGLOBE_TEST_SOURCES})
target_link_libraries(mapglobe_tests PRIVATE mapglobe_core mapglobe_doctest mapglobe_json mapglobe::lodepng
    mapglobe_sqlite)
mapglobe_program_options(mapglobe_tests)
# The shared test cases (tests/cases), recorded from MapGlobe's first version, in Python.
target_compile_definitions(mapglobe_tests PRIVATE
    MAPGLOBE_CASES_DIR="${PROJECT_SOURCE_DIR}/tests/cases"
    MAPGLOBE_REPOSITORY_DIR="${PROJECT_SOURCE_DIR}"
    MAPGLOBE_TEST_TEMP_DIR="${CMAKE_CURRENT_BINARY_DIR}/temp")

add_test(NAME unit COMMAND mapglobe_tests)
# All of them again where a number is written with a decimal comma (tests/main.cpp); skipped
# where the system has no German locale. The browser's C library has one decimal point only.
if(NOT EMSCRIPTEN)
    add_test(NAME unit_decimal_comma COMMAND mapglobe_tests)
    set_tests_properties(unit_decimal_comma PROPERTIES
        ENVIRONMENT "MAPGLOBE_TEST_LOCALE=de_DE.UTF-8" SKIP_RETURN_CODE 77)
endif()

# The Qt layer's tests: the tile store's threads and the Qt Host's store calls (with Qt, not
# in the browser). In tests/qt, so the core's tests above do not take them in.
if(TARGET mapglobe_qt AND NOT EMSCRIPTEN)
    file(GLOB MAPGLOBE_QT_TEST_SOURCES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/qt/*.cpp")
    add_executable(mapglobe_qt_tests ${MAPGLOBE_QT_TEST_SOURCES})
    target_link_libraries(mapglobe_qt_tests PRIVATE mapglobe_qt mapglobe_doctest mapglobe_sqlite
        Qt6::GuiPrivate) # QRhi, for the RHI device's test
    mapglobe_program_options(mapglobe_qt_tests)
    if(WIN32 AND TARGET Qt6::windeployqt)
        add_custom_command(TARGET mapglobe_qt_tests POST_BUILD
            COMMAND Qt6::windeployqt --no-translations --no-system-d3d-compiler
                    --no-opengl-sw --verbose 0 "$<TARGET_FILE:mapglobe_qt_tests>"
            COMMENT "Deploying Qt next to mapglobe_qt_tests")
    endif()
    add_test(NAME qt COMMAND mapglobe_qt_tests)
endif()
