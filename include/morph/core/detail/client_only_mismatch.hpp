// SPDX-License-Identifier: Apache-2.0

#pragma once

/// @file
/// Records, in every object file that includes a header whose inline code depends on `MORPH_CLIENT_ONLY`, whether
/// the macro was defined there.
///
/// The macro changes the bodies of inline functions and templates (the registrars, `Bridge::executeVia`'s local
/// path, the record and effects registrations, the form schema's record check), so every translation unit of one
/// program must agree on it: two that disagree hold two definitions of the same inline entities, and the linker keeps
/// one of them silently. MSVC and clang-cl refuse such a link (`LNK2038`) through the record below; other toolchains
/// have no equivalent and do not detect it. See `docs/spec/core/registry.md`, "`MORPH_CLIENT_ONLY`".

#ifdef _MSC_VER
#ifdef MORPH_CLIENT_ONLY
#pragma detect_mismatch("morph_client_only", "1")
#else
#pragma detect_mismatch("morph_client_only", "0")
#endif
#endif
