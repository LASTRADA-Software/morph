// SPDX-License-Identifier: Apache-2.0
//
// The other half of client_only_mismatch_client.cpp's program: built without MORPH_CLIENT_ONLY.

#include <morph/core/registry.hpp>

int serverHalf() { return 0; }  // NOLINT(misc-use-internal-linkage): called from the other translation unit
