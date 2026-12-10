# SPDX-License-Identifier: Apache-2.0
#
# Session measurements: what verifying a session token costs a call. Added by tests/bench/CMakeLists.txt after the core
# directory, which defines the target helper. The cases are hidden, selected by the tag the runner passes.

morph_bench_core_target(morph_bench_session_auth bench_session_auth.cpp VALGRIND_INSTRUCTIONS)
