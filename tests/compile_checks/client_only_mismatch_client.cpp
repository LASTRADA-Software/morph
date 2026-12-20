// SPDX-License-Identifier: Apache-2.0
//
// Half of a program whose translation units disagree on MORPH_CLIENT_ONLY: this one defines it, and
// client_only_mismatch_server.cpp does not. The two hold different definitions of the same inline registrars, so the
// program must not link; on MSVC and clang-cl the linker refuses it (LNK2038, "mismatch detected for
// 'morph_client_only'"). tests/CMakeLists.txt builds it in a ctest case that passes only on that message.

#define MORPH_CLIENT_ONLY

#include <morph/core/registry.hpp>

int serverHalf();

int main() { return serverHalf(); }
