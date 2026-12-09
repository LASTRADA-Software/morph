# SPDX-License-Identifier: Apache-2.0
#
# The Qt Quick renderer's table measurements: frame CPU time over a scroll, mount time, and the memory of a realized
# row, on the offscreen platform and the software scene graph. Added by the top-level directory beside
# tests/qt_quick, so morph::qt_quick exists. The cases are hidden, selected by the tag the runner passes.

if(NOT TARGET morph_wide_table_model)
    message(WARNING "morph_bench_qt_quick_table is not built: it needs the table test fixtures (MORPH_BUILD_UNIT_TESTS=ON).")
    return()
endif()

find_package(Qt6 REQUIRED COMPONENTS Test QuickTest)

add_executable(morph_bench_qt_quick_table
    bench_qt_quick_main.cpp
    bench_qt_quick_table.cpp
)
target_link_libraries(morph_bench_qt_quick_table
    PRIVATE
        morph::qt_quick
        Qt6::Test
        Qt6::QuickTest
        Catch2::Catch2
        morph_test_log_level
        "$<LINK_LIBRARY:WHOLE_ARCHIVE,morph_wide_table_model>"
)
# The widgets are private to morph_qt_quick (src/qt_quick/); the bench includes them as "qt_quick/<name>.hpp".
target_include_directories(morph_bench_qt_quick_table PRIVATE ${PROJECT_SOURCE_DIR}/src ${PROJECT_SOURCE_DIR}/tests)
apply_warnings(morph_bench_qt_quick_table)
if(DEFINED AF_SANITIZER)
    apply_sanitizers(morph_bench_qt_quick_table ${AF_SANITIZER})
endif()
morph_add_benchmark(morph_bench_qt_quick_table ARGS "[.benchmark]")

add_executable(morph_bench_qt_quick_rows
    bench_qt_quick_main.cpp
    bench_qt_quick_rows.cpp
)
target_link_libraries(morph_bench_qt_quick_rows
    PRIVATE
        morph::qt_quick
        Qt6::Test
        Qt6::QuickTest
        Catch2::Catch2
        morph_test_log_level
        "$<LINK_LIBRARY:WHOLE_ARCHIVE,morph_wide_table_model>"
)
target_include_directories(morph_bench_qt_quick_rows PRIVATE ${PROJECT_SOURCE_DIR}/src ${PROJECT_SOURCE_DIR}/tests)
apply_warnings(morph_bench_qt_quick_rows)
if(DEFINED AF_SANITIZER)
    apply_sanitizers(morph_bench_qt_quick_rows ${AF_SANITIZER})
endif()
morph_add_benchmark(morph_bench_qt_quick_rows ARGS "[.benchmark]")

add_executable(morph_bench_qt_quick_layout
    bench_qt_quick_main.cpp
    bench_qt_quick_layout.cpp
)
target_link_libraries(morph_bench_qt_quick_layout
    PRIVATE
        morph::qt_quick
        Qt6::Test
        Qt6::QuickTest
        Catch2::Catch2
        morph_test_log_level
)
target_include_directories(morph_bench_qt_quick_layout PRIVATE ${PROJECT_SOURCE_DIR}/src ${PROJECT_SOURCE_DIR}/tests)
apply_warnings(morph_bench_qt_quick_layout)
if(DEFINED AF_SANITIZER)
    apply_sanitizers(morph_bench_qt_quick_layout ${AF_SANITIZER})
endif()
morph_add_benchmark(morph_bench_qt_quick_layout ARGS "[.benchmark]")
