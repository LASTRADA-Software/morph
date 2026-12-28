// SPDX-License-Identifier: Apache-2.0

#pragma once
#include "procedure_types.hpp"

/// @file
/// @brief `AcquiredHandles`, what `ProcedureContext::acquire` returns. `procedure.hpp` includes it.
///
/// Specified in `docs/spec/core/procedures.md`.

namespace morph::procedure {

template <typename Model>
class Acquired;

/// @brief What `ProcedureContext::acquire` returns: one handle per model, in the order they were named, to be
///        unpacked: `auto [invoices, ledger] = co_await context.acquire<Invoices, Ledger>(...)`.
///
/// Each number of models has its own plain struct, with one public member per handle, `h0`, `h1` and so on. It must
/// not become a `std::tuple`, nor specialise `std::tuple_size`: when the `co_await` of the statement above throws, the
/// code gcc 15 makes for a tuple-like type destroys a value that was never made. A plain struct is unpacked by its
/// members, which that compiler gets right.
/// @tparam Models The model types: from one to `kMaxAcquired`.
template <typename... Models>
struct AcquiredHandles;

/// @cond detail
template <typename M0>
struct AcquiredHandles<M0> {
    Acquired<M0> h0;
};

template <typename M0, typename M1>
struct AcquiredHandles<M0, M1> {
    Acquired<M0> h0;
    Acquired<M1> h1;
};

template <typename M0, typename M1, typename M2>
struct AcquiredHandles<M0, M1, M2> {
    Acquired<M0> h0;
    Acquired<M1> h1;
    Acquired<M2> h2;
};

template <typename M0, typename M1, typename M2, typename M3>
struct AcquiredHandles<M0, M1, M2, M3> {
    Acquired<M0> h0;
    Acquired<M1> h1;
    Acquired<M2> h2;
    Acquired<M3> h3;
};

template <typename M0, typename M1, typename M2, typename M3, typename M4>
struct AcquiredHandles<M0, M1, M2, M3, M4> {
    Acquired<M0> h0;
    Acquired<M1> h1;
    Acquired<M2> h2;
    Acquired<M3> h3;
    Acquired<M4> h4;
};

template <typename M0, typename M1, typename M2, typename M3, typename M4, typename M5>
struct AcquiredHandles<M0, M1, M2, M3, M4, M5> {
    Acquired<M0> h0;
    Acquired<M1> h1;
    Acquired<M2> h2;
    Acquired<M3> h3;
    Acquired<M4> h4;
    Acquired<M5> h5;
};

template <typename M0, typename M1, typename M2, typename M3, typename M4, typename M5, typename M6>
struct AcquiredHandles<M0, M1, M2, M3, M4, M5, M6> {
    Acquired<M0> h0;
    Acquired<M1> h1;
    Acquired<M2> h2;
    Acquired<M3> h3;
    Acquired<M4> h4;
    Acquired<M5> h5;
    Acquired<M6> h6;
};

template <typename M0, typename M1, typename M2, typename M3, typename M4, typename M5, typename M6, typename M7>
struct AcquiredHandles<M0, M1, M2, M3, M4, M5, M6, M7> {
    Acquired<M0> h0;
    Acquired<M1> h1;
    Acquired<M2> h2;
    Acquired<M3> h3;
    Acquired<M4> h4;
    Acquired<M5> h5;
    Acquired<M6> h6;
    Acquired<M7> h7;
};

template <typename M0, typename M1, typename M2, typename M3, typename M4, typename M5, typename M6, typename M7,
          typename M8>
struct AcquiredHandles<M0, M1, M2, M3, M4, M5, M6, M7, M8> {
    Acquired<M0> h0;
    Acquired<M1> h1;
    Acquired<M2> h2;
    Acquired<M3> h3;
    Acquired<M4> h4;
    Acquired<M5> h5;
    Acquired<M6> h6;
    Acquired<M7> h7;
    Acquired<M8> h8;
};

template <typename M0, typename M1, typename M2, typename M3, typename M4, typename M5, typename M6, typename M7,
          typename M8, typename M9>
struct AcquiredHandles<M0, M1, M2, M3, M4, M5, M6, M7, M8, M9> {
    Acquired<M0> h0;
    Acquired<M1> h1;
    Acquired<M2> h2;
    Acquired<M3> h3;
    Acquired<M4> h4;
    Acquired<M5> h5;
    Acquired<M6> h6;
    Acquired<M7> h7;
    Acquired<M8> h8;
    Acquired<M9> h9;
};

template <typename M0, typename M1, typename M2, typename M3, typename M4, typename M5, typename M6, typename M7,
          typename M8, typename M9, typename M10>
struct AcquiredHandles<M0, M1, M2, M3, M4, M5, M6, M7, M8, M9, M10> {
    Acquired<M0> h0;
    Acquired<M1> h1;
    Acquired<M2> h2;
    Acquired<M3> h3;
    Acquired<M4> h4;
    Acquired<M5> h5;
    Acquired<M6> h6;
    Acquired<M7> h7;
    Acquired<M8> h8;
    Acquired<M9> h9;
    Acquired<M10> h10;
};

template <typename M0, typename M1, typename M2, typename M3, typename M4, typename M5, typename M6, typename M7,
          typename M8, typename M9, typename M10, typename M11>
struct AcquiredHandles<M0, M1, M2, M3, M4, M5, M6, M7, M8, M9, M10, M11> {
    Acquired<M0> h0;
    Acquired<M1> h1;
    Acquired<M2> h2;
    Acquired<M3> h3;
    Acquired<M4> h4;
    Acquired<M5> h5;
    Acquired<M6> h6;
    Acquired<M7> h7;
    Acquired<M8> h8;
    Acquired<M9> h9;
    Acquired<M10> h10;
    Acquired<M11> h11;
};

template <typename M0, typename M1, typename M2, typename M3, typename M4, typename M5, typename M6, typename M7,
          typename M8, typename M9, typename M10, typename M11, typename M12>
struct AcquiredHandles<M0, M1, M2, M3, M4, M5, M6, M7, M8, M9, M10, M11, M12> {
    Acquired<M0> h0;
    Acquired<M1> h1;
    Acquired<M2> h2;
    Acquired<M3> h3;
    Acquired<M4> h4;
    Acquired<M5> h5;
    Acquired<M6> h6;
    Acquired<M7> h7;
    Acquired<M8> h8;
    Acquired<M9> h9;
    Acquired<M10> h10;
    Acquired<M11> h11;
    Acquired<M12> h12;
};

template <typename M0, typename M1, typename M2, typename M3, typename M4, typename M5, typename M6, typename M7,
          typename M8, typename M9, typename M10, typename M11, typename M12, typename M13>
struct AcquiredHandles<M0, M1, M2, M3, M4, M5, M6, M7, M8, M9, M10, M11, M12, M13> {
    Acquired<M0> h0;
    Acquired<M1> h1;
    Acquired<M2> h2;
    Acquired<M3> h3;
    Acquired<M4> h4;
    Acquired<M5> h5;
    Acquired<M6> h6;
    Acquired<M7> h7;
    Acquired<M8> h8;
    Acquired<M9> h9;
    Acquired<M10> h10;
    Acquired<M11> h11;
    Acquired<M12> h12;
    Acquired<M13> h13;
};

template <typename M0, typename M1, typename M2, typename M3, typename M4, typename M5, typename M6, typename M7,
          typename M8, typename M9, typename M10, typename M11, typename M12, typename M13, typename M14>
struct AcquiredHandles<M0, M1, M2, M3, M4, M5, M6, M7, M8, M9, M10, M11, M12, M13, M14> {
    Acquired<M0> h0;
    Acquired<M1> h1;
    Acquired<M2> h2;
    Acquired<M3> h3;
    Acquired<M4> h4;
    Acquired<M5> h5;
    Acquired<M6> h6;
    Acquired<M7> h7;
    Acquired<M8> h8;
    Acquired<M9> h9;
    Acquired<M10> h10;
    Acquired<M11> h11;
    Acquired<M12> h12;
    Acquired<M13> h13;
    Acquired<M14> h14;
};

template <typename M0, typename M1, typename M2, typename M3, typename M4, typename M5, typename M6, typename M7,
          typename M8, typename M9, typename M10, typename M11, typename M12, typename M13, typename M14, typename M15>
struct AcquiredHandles<M0, M1, M2, M3, M4, M5, M6, M7, M8, M9, M10, M11, M12, M13, M14, M15> {
    Acquired<M0> h0;
    Acquired<M1> h1;
    Acquired<M2> h2;
    Acquired<M3> h3;
    Acquired<M4> h4;
    Acquired<M5> h5;
    Acquired<M6> h6;
    Acquired<M7> h7;
    Acquired<M8> h8;
    Acquired<M9> h9;
    Acquired<M10> h10;
    Acquired<M11> h11;
    Acquired<M12> h12;
    Acquired<M13> h13;
    Acquired<M14> h14;
    Acquired<M15> h15;
};

static_assert(kMaxAcquired == 16, "AcquiredHandles has one specialisation for each number up to kMaxAcquired");
/// @endcond

}  // namespace morph::procedure
