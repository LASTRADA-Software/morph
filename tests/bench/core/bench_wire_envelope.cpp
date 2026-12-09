// SPDX-License-Identifier: Apache-2.0
//
// What the wire envelope costs around a table-page-sized payload: bytes on the wire, heap allocations and retired
// instructions per encode and per decode, and the time of each, for two envelope forms.
//
//   escaped  the form `morph::wire::encode` and `decode` produce: `body` is a string, so the payload's JSON is escaped
//            into the envelope's JSON on write and unescaped into a new string on read.
//   raw      the payload embedded as a JSON value (`glz::raw_json`), so the envelope neither escapes nor unescapes it.
//            Modelled by a struct local to this file with the same discriminator, call id and body; the library has no
//            such form, so this series is the cost a raw-body envelope would have, not something the library emits.
//
// The cases that carry a payload page are "ok reply" (a server's reply: encode, then the client's decode and read of
// the page) and "changes event" (a server push: the payload wrapped in an event body, then the envelope). Each also
// records the page codec alone (write then read of the page without any envelope), so the envelope's share of one
// codec round trip can be read off the same file.
//
// Allocations and bytes requested are counted on the calling thread's whole process; the work is single-threaded, so
// they are exact. Instructions come from `bench_instruction_meter.hpp`: the hardware counter, or Valgrind's count when
// the binary runs under it (then only the instructions are measured). Where neither can be read those metrics are not
// written and the binary says so, while every other metric still is.
//
// Build: `-DMORPH_BUILD_BENCHMARKS=ON`, target `morph_bench_wire`.

#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <format>
#include <functional>
#include <glaze/glaze.hpp>
#include <morph/core/wire.hpp>
#include <optional>
#include <print>
#include <string>
#include <utility>
#include <vector>

#include "bench/bench_alloc_counter.hpp"
#include "bench/bench_harness.hpp"
#include "bench/bench_instruction_meter.hpp"

// External linkage, so glaze can mangle the reflected type names.
// One row of a table page: a mix of ids, numbers, short and longer strings and a flag, the shape a generic table page
// carries.
struct BenchWirePageRow {
    std::int64_t id = 0;
    std::string name;
    std::string status;
    std::string owner;
    double quantity = 0.0;
    double price = 0.0;
    std::string note;
    std::string created;
    bool active = false;
    std::int64_t version = 0;
    std::string category;
    std::string site;
};

struct BenchWirePage {
    std::vector<BenchWirePageRow> rows;
    std::int64_t total = 0;
    std::int64_t offset = 0;
};

// The proposed form: the payload is a JSON value inside the envelope, not a string.
struct BenchWireRawEnvelope {
    std::string kind;
    std::uint64_t callId = 0;
    glz::raw_json body;
};

namespace {

BenchWirePage makePage(std::size_t rows) {
    BenchWirePage page;
    page.total = 100'000;
    for (std::size_t i = 0; i < rows; ++i) {
        auto const n = static_cast<std::int64_t>(i);
        page.rows.push_back(BenchWirePageRow{.id = n + 1,
                                             .name = std::format("Specimen {:05}", i),
                                             .status = i % 3 == 0 ? "received" : "in progress",
                                             .owner = "analyst.name@example.org",
                                             .quantity = static_cast<double>(i) * 1.25,
                                             .price = static_cast<double>(i % 97) + 0.5,
                                             .note = "Stored at 4 C, handle with care; resample after the second pass",
                                             .created = "2026-12-09T10:15:02Z",
                                             .active = i % 2 == 0,
                                             .version = n % 7,
                                             .category = "reagent",
                                             .site = "Building 3, room 214"});
    }
    return page;
}

constexpr glz::opts kLenient{.null_terminated = false, .error_on_unknown_keys = false};

// A failed check inside a counting window aborts: Catch's assertion machinery allocates, which would be counted.
void check(bool ok, char const* what) {
    if (!ok) {
        static_cast<void>(std::fputs(what, stderr));
        std::abort();
    }
}

std::string writeJson(auto const& value) {
    auto json = glz::write_json(value);
    check(json.has_value(), "glz::write_json failed\n");
    return std::move(*json);
}

template <typename T>
T readJson(std::string_view json) {
    T out{};
    check(!glz::read<kLenient>(out, json), "glz::read failed\n");
    return out;
}

// One envelope form over one payload: how it writes a message and how the receiver reads the payload back out.
struct Form {
    std::string name;
    std::function<std::string()> encode;
    // Decodes the wire text and returns the payload text the receiver parses.
    std::function<std::string(std::string const&)> decode;
};

Form escapedForm(std::string const& kind, std::string const& body) {
    return {.name = "escaped",
            .encode =
                [kind, body] {
                    morph::wire::Envelope env;
                    env.kind = kind;
                    env.callId = 7;
                    env.body = body;
                    return morph::wire::encode(env);
                },
            .decode = [](std::string const& wire) { return morph::wire::decode(wire).body; }};
}

Form rawForm(std::string const& kind, std::string const& body) {
    return {.name = "raw",
            .encode =
                [kind, body] {
                    return writeJson(BenchWireRawEnvelope{.kind = kind, .callId = 7, .body = glz::raw_json{body}});
                },
            .decode =
                [](std::string const& wire) {
                    BenchWireRawEnvelope env;
                    check(!glz::read<kLenient>(env, wire), "glz::read failed\n");
                    return std::move(env.body.str);
                }};
}

constexpr int kCountedOps = 20;
constexpr int kInstructionOps = 200;
constexpr int kTimedOps = 100;
constexpr int kTimedRuns = 15;

std::vector<double> microsPerOp(std::function<void()> const& op) {
    auto samples = morph::bench::repeat({.warmup = 3, .runs = kTimedRuns}, [&] {
        for (int i = 0; i < kTimedOps; ++i) {
            op();
        }
    });
    for (auto& sample : samples) {
        sample = sample * 1000.0 / kTimedOps;
    }
    return samples;
}

// The metrics of one operation: allocations and bytes per call, instructions per call when a counter opened, and the
// time per call.
void measure(morph::bench::Case& bench, std::string const& what, std::function<void()> const& op) {
    for (int i = 0; i < 5; ++i) {
        op();
    }
    // An encode of a small payload is a few thousand instructions, and the alignment of the buffers its copies run
    // over moves it by up to 9% between runs on the hardware and 2% under Valgrind; a decode or a codec pass is far
    // longer and moves by less than 1%.
    morph::bench::InstructionTolerance const band =
        what == "encode" ? morph::bench::InstructionTolerance{.perf = 0.2, .callgrind = 0.05}
                         : morph::bench::InstructionTolerance{.perf = 0.03, .callgrind = 0.02};
    morph::bench::recordInstructions(bench, "instructions per " + what, kInstructionOps, band, [&] {
        for (int i = 0; i < kInstructionOps; ++i) {
            op();
        }
    });
    if (morph::bench::instructionsOnly()) {
        return;
    }
    morph::bench::startAllocCount();
    for (int i = 0; i < kCountedOps; ++i) {
        op();
    }
    auto const counted = morph::bench::stopAllocCount();
    bench.count("allocations " + what, static_cast<double>(counted.allocations) / kCountedOps);
    bench.size("requested bytes " + what, static_cast<double>(counted.bytes) / kCountedOps);
    bench.time("time " + what, microsPerOp(op), "us");
}

// Writes one case: the wire size, then the encode and the decode of @p form.
void measureForm(std::string const& caseName, std::size_t rows, Form const& form,
                 std::function<void(std::string const&)> const& parse) {
    morph::bench::Case bench{"wire", caseName};
    bench.param("rows", rows).param("form", form.name);
    auto const wire = form.encode();
    parse(form.decode(wire));
    bench.size("wire bytes", static_cast<double>(wire.size()));
    measure(bench, "encode", [&] {
        auto const text = form.encode();
        check(!text.empty(), "empty encode\n");
    });
    // The decode and the receiver's parse of the payload, which is what a client does with a reply.
    measure(bench, "decode and parse", [&] { parse(form.decode(wire)); });
    std::println("{:<14} rows={:<4} {:<8} {} wire bytes", caseName, rows, form.name, wire.size());
}

}  // namespace

TEST_CASE("wire benchmark: an ok reply around a table page", "[.benchmark][wire][instructions]") {
    for (std::size_t const rows : {std::size_t{50}, std::size_t{200}}) {
        BenchWirePage const page = makePage(rows);
        std::string const body = writeJson(page);
        auto const parse = [rows](std::string const& payload) {
            auto const read = readJson<BenchWirePage>(payload);
            check(read.rows.size() == rows, "page rows differ\n");
        };
        measureForm("ok reply", rows, escapedForm("ok", body), parse);
        measureForm("ok reply", rows, rawForm("ok", body), parse);

        // The page codec on its own: what a round trip costs before any envelope is involved.
        morph::bench::Case codec{"wire", "page codec without an envelope"};
        codec.param("rows", rows);
        codec.size("payload bytes", static_cast<double>(body.size()));
        measure(codec, "write", [&] {
            auto const text = writeJson(page);
            check(!text.empty(), "empty encode\n");
        });
        measure(codec, "read", [&] { parse(body); });
    }
}

TEST_CASE("wire benchmark: a changes event", "[.benchmark][wire][instructions]") {
    morph::wire::ChangesBody changes;
    for (int record = 0; record < 20; ++record) {
        morph::effects::RecordChange change;
        change.record = std::format("Lims.Specimen{}", record);
        std::vector<glz::raw_json> keys;
        keys.reserve(8);
        for (int key = 0; key < 8; ++key) {
            keys.emplace_back(std::format("{}", (record * 100) + key));
        }
        change.keys = std::move(keys);
        changes.records.push_back(std::move(change));
    }
    std::string const payload = writeJson(changes);
    auto const parse = [](std::string const& eventBody) {
        auto const event = readJson<morph::wire::EventBody>(eventBody);
        check(event.topic == morph::wire::kChangesTopic, "wrong topic\n");
        auto const read = morph::wire::readChangesBody(event.payload.str);
        check(read.has_value() && read->records.size() == 20, "changes differ\n");
    };
    morph::wire::EventBody const event{.topic = std::string{morph::wire::kChangesTopic},
                                       .payload = glz::raw_json{payload}};
    std::string const eventBody = writeJson(event);
    measureForm("changes event", 20, escapedForm(std::string{morph::wire::kEventKind}, eventBody), parse);
    measureForm("changes event", 20, rawForm(std::string{morph::wire::kEventKind}, eventBody), parse);
}
