# SPDX-License-Identifier: Apache-2.0
#
# B5 and U8 (docs/spec/table/table.md, "Benchmarks"): the Qt for WebAssembly build of the frontend baseline, run in
# a headless browser by scripts/bench/wasm_run.py. No ctest test: its result is the records it prints to the console.

find_package(Qt6 REQUIRED COMPONENTS Test)

# Qt for WebAssembly is static: the QML plugins of the modules the renderer's QML imports (QtQuick, Controls in the
# Basic style, Layouts, Dialogs) are linked in, each with its static initializer. Named rather than scanned, since a
# page owns no QML module for qmlimportscanner to read. Without them the renderer's own QML does not compile.
function(morph_wasm_page_link_qml_plugins target)
    foreach(_plugin IN ITEMS qmlplugin qtquick2plugin qquicklayoutsplugin qtquicktemplates2plugin
                             qtquickcontrols2plugin qtquickcontrols2implplugin qtquickcontrols2basicstyleplugin
                             qtquickcontrols2basicstyleimplplugin qtquickdialogsplugin qtquickdialogs2quickimplplugin)
        if(TARGET Qt6::${_plugin})
            target_link_libraries(${target} PRIVATE Qt6::${_plugin})
        endif()
        if(TARGET Qt6::${_plugin}_init)
            target_link_libraries(${target} PRIVATE Qt6::${_plugin}_init)
        endif()
    endforeach()
endfunction()

qt_add_executable(wide_rows_baseline wide_rows_baseline.cpp)
target_link_libraries(wide_rows_baseline PRIVATE morph::qt_quick morph_wide_table_model)
target_include_directories(wide_rows_baseline PRIVATE ${PROJECT_SOURCE_DIR}/src ${PROJECT_SOURCE_DIR}/tests)
target_link_options(wide_rows_baseline PRIVATE -sALLOW_MEMORY_GROWTH=1 -sMAXIMUM_MEMORY=4GB)
morph_wasm_page_link_qml_plugins(wide_rows_baseline)
apply_warnings(wide_rows_baseline)

# U8 (docs/spec/table/table.md, "Benchmarks: every surface"): the interpreter's sort and the column window's scrolls in
# the browser, over a `rows` table of 20,000 and a model-backed table of 100,000 x 300. The fixture's registrations are
# linked whole, as the native executables link them, so the model is found by its type id.
qt_add_executable(u8_scrolls u8_scrolls.cpp)
target_link_libraries(u8_scrolls PRIVATE morph::qt_quick Qt6::Test "$<LINK_LIBRARY:WHOLE_ARCHIVE,morph_wide_table_model>")
target_include_directories(u8_scrolls PRIVATE ${PROJECT_SOURCE_DIR}/src ${PROJECT_SOURCE_DIR}/tests)
target_link_options(u8_scrolls PRIVATE -sALLOW_MEMORY_GROWTH=1 -sMAXIMUM_MEMORY=4GB)
morph_wasm_page_link_qml_plugins(u8_scrolls)
apply_warnings(u8_scrolls)
