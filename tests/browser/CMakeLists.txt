# SPDX-License-Identifier: Apache-2.0
#
# The browser's end-to-end tests: native servers that a WebAssembly client, run in a headless browser, talks to. The
# browser side is driven by the Node scripts beside them (see file_transfer.mjs), not by ctest: it needs the
# WebAssembly build of the client, which is a separate tree.

add_executable(file_transfer_server file_transfer_server.cpp)
target_link_libraries(file_transfer_server PRIVATE morph::morph morph::qt morph_qt_impl)
apply_warnings(file_transfer_server)
if(DEFINED AF_SANITIZER)
    apply_sanitizers(file_transfer_server ${AF_SANITIZER})
endif()
