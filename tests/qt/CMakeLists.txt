# ── Helper binaries for the process-separation tests ────────────────────────
# qt_test_server / qt_test_client are spawned by the unit test as separate
# processes so the WebSocket layer is exercised across a real OS boundary.

add_executable(qt_test_server qt_test_server_main.cpp qt_test_models.hpp)
target_link_libraries(qt_test_server PRIVATE morph_qt_impl)
morph_suppress_test_dialogs(qt_test_server)
apply_warnings(qt_test_server)

add_executable(qt_test_client qt_test_client_main.cpp qt_test_models.hpp)
target_link_libraries(qt_test_client PRIVATE morph_qt_impl)
morph_suppress_test_dialogs(qt_test_client)
apply_warnings(qt_test_client)

# AF_SANITIZER, for the same reason these two carry apply_coverage(): the
# include/morph/qt code exercised across the process boundary only runs *here*,
# in the spawned child, so a sanitizer applied to the parent alone watches the
# half of the conversation that is not being tested. An instrumented
# child reports on its own stderr and exits non-zero, which the parent's
# process-exit assertions already surface.
if(DEFINED AF_SANITIZER)
    apply_sanitizers(qt_test_server ${AF_SANITIZER})
    apply_sanitizers(qt_test_client ${AF_SANITIZER})
endif()

# TEST although neither is a ctest case: they are the other end of the
# process-separation tests above, so the include/morph/qt code exercised across
# that OS boundary only exists in *these* two binaries' coverage mapping. An
# instrumented child writes its own .profraw (LLVM_PROFILE_FILE's %p is per
# process and the environment is inherited across the spawn), and llvm-cov can
# only map it back through the binary that produced it -- see apply_coverage()
# in cmake/compiler_options.cmake, and check_coverage_objects.sh for what "instrumented but not
# handed to llvm-cov" costs.
if(AF_COVERAGE)
    apply_coverage(qt_test_server TEST)
    apply_coverage(qt_test_client TEST)
endif()

# ── Catch2 tests ─────────────────────────────────────────────────────────────

add_executable(morph_qt_tests
    test_qt_chat_live.cpp
    test_qt_chat_provider.cpp
    test_qt_executor_teardown.cpp
    test_qt_keywords.cpp
    test_qt_offline_queue.cpp
    test_qt_transcriber.cpp
    test_qt_websocket.cpp
    test_qt_websocket_adversarial.cpp
)

if(MORPH_ENABLE_DICTATION)
    target_sources(morph_qt_tests PRIVATE test_qt_dictation_recorder.cpp)
endif()

target_link_libraries(morph_qt_tests
    PRIVATE
        morph_qt_impl
        # Our own main() controls the QCoreApplication lifetime, so this cannot
        # link morph_test_main; morph_test_log_level carries the --log-level
        # helper that main calls instead.
        Catch2::Catch2
        morph_test_log_level
)

set_target_properties(morph_qt_tests PROPERTIES AUTOMOC ON)
apply_warnings(morph_qt_tests)

# Was missing entirely, so this suite was never instrumented and contributed
# nothing to the coverage number while the CI coverage leg configured
# -DMORPH_BUILD_QT=ON and ran it -- include/morph/qt showed 13 lines in the
# uploaded report.
if(AF_COVERAGE)
    apply_coverage(morph_qt_tests)
endif()

# Was missing for the same reason and with the same consequence as the coverage
# block above: morph is header-only, so this target compiled its own
# uninstrumented copy of every include/morph/qt header while a job named for a
# sanitizer ran the suite and learned nothing from it.
if(DEFINED AF_SANITIZER)
    apply_sanitizers(morph_qt_tests ${AF_SANITIZER})
endif()

# Make sure the helpers exist before the test binary tries to spawn them.
add_dependencies(morph_qt_tests qt_test_server qt_test_client)

target_compile_definitions(morph_qt_tests PRIVATE
    TESTS_CERTS_DIR="${CMAKE_SOURCE_DIR}/tests/certs"
    QT_TEST_SERVER_BIN="$<TARGET_FILE:qt_test_server>"
    QT_TEST_CLIENT_BIN="$<TARGET_FILE:qt_test_client>"
)

include(Catch)

# Qt DLLs must be findable at both test discovery and run time on Windows.
# DL_PATHS prepends to PATH (Windows) / LD_LIBRARY_PATH (Linux) / DYLD_LIBRARY_PATH (macOS).
get_target_property(_qt_core_dll Qt6::Core IMPORTED_LOCATION)
cmake_path(GET _qt_core_dll PARENT_PATH _qt_bin_dir)

catch_discover_tests(morph_qt_tests
    DISCOVERY_MODE POST_BUILD
    DL_PATHS "${_qt_bin_dir}"
    PROPERTIES TIMEOUT 120
)

# ── QT_NO_SSL compile guard ───────────────────────────────────────────────────
# Configure-time proof that qt_websocket_backend.cpp/.hpp AND
# qt_websocket_server.cpp/.hpp compile against an SSL-less Qt (QT_NO_SSL) --
# the standard Qt-for-WebAssembly configuration -- without needing an actual
# SSL-less Qt install to test against. Qt's own <QSslConfiguration> header
# self-guards on this exact macro (`#ifndef QT_NO_SSL ... #endif // QT_NO_SSL`)
# regardless of how the linked Qt was actually built, so forcing the macro
# against this project's normal SSL-enabled Qt reliably reproduces the same
# "QSslConfiguration is an incomplete type" failure an actual SSL-less Qt hits
# -- confirmed by compiling the pre-fix source this way, which fails with
# exactly that error. Both source files are compiled into the same
# try_compile target because they both live in the morph_qt_impl target
# (see CMakeLists.txt) and must independently satisfy the guard for that
# target to build under QT_NO_SSL.
# See qt_websocket_backend.hpp's / qt_websocket_server.hpp's class doc
# comments, "SSL-less Qt builds".
#
# get_target_property() rather than generator expressions in CMAKE_FLAGS:
# try_compile() runs its nested configure immediately, at ordinary configure
# time, before generator expressions would be evaluated (same rationale as
# the MORPH_REQUIRE_VETTED_HMAC / MORPH_CLIENT_ONLY guards in
# tests/CMakeLists.txt). Qt6::Core/Network/WebSockets are imported targets
# from find_package(Qt6 ...), so (unlike the plain INTERFACE `morph` target)
# they can be passed via LINK_LIBRARIES directly.
get_target_property(MORPH_QT_NO_SSL_GUARD_MORPH_INCLUDE_DIRS morph INTERFACE_INCLUDE_DIRECTORIES)
get_target_property(MORPH_QT_NO_SSL_GUARD_GLAZE_INCLUDE_DIRS glaze::glaze INTERFACE_INCLUDE_DIRECTORIES)
list(APPEND MORPH_QT_NO_SSL_GUARD_MORPH_INCLUDE_DIRS ${MORPH_QT_NO_SSL_GUARD_GLAZE_INCLUDE_DIRS})
# core-cpp's headers, for the reason tests/CMakeLists.txt's guards spell them out.
list(APPEND MORPH_QT_NO_SSL_GUARD_MORPH_INCLUDE_DIRS "${core-cpp_SOURCE_DIR}/src" "${core-cpp_BINARY_DIR}/include")
string(REPLACE ";" "\\;" MORPH_QT_NO_SSL_GUARD_MORPH_INCLUDE_DIRS "${MORPH_QT_NO_SSL_GUARD_MORPH_INCLUDE_DIRS}")

# QtWebSocketServer is a Q_OBJECT type, so the try_compile executable below
# needs its moc-generated translation unit to provide the vtable/metaobject
# data -- unlike QtWebSocketBackend (not a QObject), which needs no such file.
get_target_property(MORPH_QT_NO_SSL_GUARD_MOC_EXE Qt6::moc IMPORTED_LOCATION)
set(MORPH_QT_NO_SSL_GUARD_MOC_OUT "${CMAKE_CURRENT_BINARY_DIR}/qt_no_ssl_guard_moc_qt_websocket_server.cpp")
execute_process(
    COMMAND "${MORPH_QT_NO_SSL_GUARD_MOC_EXE}" -DQT_NO_SSL
        "${CMAKE_SOURCE_DIR}/include/morph/qt/qt_websocket_server.hpp"
        -o "${MORPH_QT_NO_SSL_GUARD_MOC_OUT}"
    RESULT_VARIABLE MORPH_QT_NO_SSL_GUARD_MOC_RESULT
    ERROR_VARIABLE MORPH_QT_NO_SSL_GUARD_MOC_ERROR
)
if(NOT MORPH_QT_NO_SSL_GUARD_MOC_RESULT EQUAL 0)
    message(FATAL_ERROR
        "Failed to moc qt_websocket_server.hpp for the QT_NO_SSL guard: "
        "${MORPH_QT_NO_SSL_GUARD_MOC_ERROR}")
endif()

# Compiled into a static library, not linked into an executable: the guard is
# about compiling under QT_NO_SSL, and the code now references core-cpp's
# compiled modules (through TimeoutScheduler), which a try_compile() scratch
# project cannot link -- they are built by this project, after configure.
unset(MORPH_QT_NO_SSL_GUARD_COMPILES CACHE)
set(_morph_saved_try_compile_target_type "${CMAKE_TRY_COMPILE_TARGET_TYPE}")
set(CMAKE_TRY_COMPILE_TARGET_TYPE STATIC_LIBRARY)
# The scratch project takes none of this project's options, and the server's source has more sections in a debug build
# than MSVC's default object format holds.
set(MORPH_QT_NO_SSL_GUARD_OPTIONS "-DQT_NO_SSL")
if(MSVC)
    list(APPEND MORPH_QT_NO_SSL_GUARD_OPTIONS "/bigobj")
endif()
try_compile(MORPH_QT_NO_SSL_GUARD_COMPILES
    SOURCES
        "${CMAKE_SOURCE_DIR}/src/qt/qt_websocket_backend.cpp"
        "${CMAKE_SOURCE_DIR}/src/qt/qt_websocket_server.cpp"
        "${MORPH_QT_NO_SSL_GUARD_MOC_OUT}"
        "${CMAKE_CURRENT_SOURCE_DIR}/../compile_checks/qt_no_ssl_main.cpp"
    LINK_LIBRARIES Qt6::Core Qt6::Network Qt6::WebSockets
    CMAKE_FLAGS "-DINCLUDE_DIRECTORIES=${MORPH_QT_NO_SSL_GUARD_MORPH_INCLUDE_DIRS}"
    CXX_STANDARD 23
    COMPILE_DEFINITIONS ${MORPH_QT_NO_SSL_GUARD_OPTIONS}
)
set(CMAKE_TRY_COMPILE_TARGET_TYPE "${_morph_saved_try_compile_target_type}")
unset(_morph_saved_try_compile_target_type)
if(NOT MORPH_QT_NO_SSL_GUARD_COMPILES)
    message(FATAL_ERROR
        "QT_NO_SSL guard check failed: src/qt/qt_websocket_backend.cpp and/or "
        "src/qt/qt_websocket_server.cpp failed to compile with QT_NO_SSL "
        "defined. An SSL-less Qt build (including "
        "the standard Qt-for-WebAssembly configuration) must still compile "
        "these files -- see qt_websocket_backend.hpp's / qt_websocket_server.hpp's "
        "class doc comments, "
        "\"SSL-less Qt builds\".")
endif()
