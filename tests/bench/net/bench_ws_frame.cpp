// SPDX-License-Identifier: Apache-2.0
//
// What encoding and decoding one WebSocket frame costs, against what copying the same bytes costs.
//
// "frame encode" is `encodeWsFrame` for a payload of 64 bytes to 1 MiB, masked (a client's frame) and unmasked (a
// server's). "payload copy" is a `std::string` copy of the same bytes, the floor an encode cannot go under: the ratio
// of the two, measured in pairs inside each run so a slow moment moves both, is recorded as "encode time over copy
// time". "frame decode" feeds one frame to a `WsFrameReader` and takes its payload out, masked and unmasked. "buffered
// frames" feeds many small masked frames to one reader at once and drains it, the way a read that returns a burst
// does, so the time per frame shows whether draining a buffer costs more per frame the more frames it holds.
//
// Allocations per frame are exact and counted, so they gate; times are distributions over repeated runs.
//
// Build: `-DMORPH_BUILD_BENCHMARKS=ON -DMORPH_BUILD_NET=ON`, target `morph_bench_ws_frame`.

#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <morph/net/detail/ws_frame.hpp>
#include <print>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "bench/bench_alloc_counter.hpp"
#include "bench/bench_harness.hpp"
#include "bench/bench_instruction_meter.hpp"

namespace {

using ::morph::net::detail::encodeWsFrame;
using ::morph::net::detail::WsFrameReader;
using ::morph::net::detail::WsOpcode;

constexpr int kRuns = 15;
constexpr std::size_t kBytesPerRun = std::size_t{4} * 1024 * 1024;
// A masked frame costs tens of microseconds whatever its size, so the count of frames in a run is capped as well.
constexpr std::size_t kMaxOpsPerRun = 4096;
constexpr std::size_t kCountedOps = 20;

// Written to by every operation so the optimiser cannot drop one whose result is otherwise unused.
std::size_t& sink() {
    static std::size_t value = 0;
    return value;
}

std::string payloadOf(std::size_t size) {
    std::string payload(size, '\0');
    for (std::size_t i = 0; i < size; ++i) {
        payload[i] = static_cast<char>('a' + (i * 7 % 26));
    }
    return payload;
}

std::size_t opsPerRun(std::size_t size) {
    return std::clamp<std::size_t>(kBytesPerRun / std::max<std::size_t>(size, 64), 1, kMaxOpsPerRun);
}

// Nanoseconds per call of @p op, once per run.
template <typename Op>
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): a count of operations, then of runs.
std::vector<double> nanosPerOp(std::size_t ops, int runs, Op const& op) {
    std::vector<double> samples;
    for (int run = -2; run < runs; ++run) {
        auto const began = std::chrono::steady_clock::now();
        for (std::size_t i = 0; i < ops; ++i) {
            op();
        }
        auto const elapsed =
            std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - began).count();
        if (run >= 0) {
            samples.push_back(elapsed / static_cast<double>(ops));
        }
    }
    return samples;
}

template <typename Op>
double allocationsPerOp(Op const& op) {
    op();
    morph::bench::startAllocCount();
    for (std::size_t i = 0; i < kCountedOps; ++i) {
        op();
    }
    return static_cast<double>(morph::bench::stopAllocCount().allocations) / static_cast<double>(kCountedOps);
}

std::string_view maskedName(bool masked) { return masked ? "masked" : "unmasked"; }

}  // namespace

TEST_CASE("ws frame benchmark: encode against a plain copy", "[.benchmark][ws]") {
    for (std::size_t const size : {std::size_t{64}, std::size_t{4096}, std::size_t{65536}, std::size_t{1048576}}) {
        std::string const payload = payloadOf(size);
        auto const ops = opsPerRun(size);
        auto const copy = [&] {
            // The copy is what is measured.
            // NOLINTNEXTLINE(performance-unnecessary-copy-initialization)
            std::string const out{payload};
            sink() += out.size() + static_cast<std::size_t>(out[out.size() / 2]);
        };
        auto const copySamples = nanosPerOp(ops, kRuns, copy);
        {
            morph::bench::Case bench{"ws-frame", "payload copy"};
            bench.param("payload bytes", size);
            bench.time("time per copy", copySamples, "ns");
            bench.count("allocations per copy", allocationsPerOp(copy));
        }
        for (bool const masked : {true, false}) {
            auto const encode = [&] {
                std::string out = encodeWsFrame(WsOpcode::kText, payload, masked);
                sink() += out.size() + static_cast<std::size_t>(out[out.size() / 2]);
            };
            // Pairs: each run times a batch of encodes and a batch of copies back to back.
            std::vector<double> encodeSamples;
            std::vector<double> ratios;
            for (int run = -2; run < kRuns; ++run) {
                auto const encodeNanos = nanosPerOp(ops, 1, encode);
                auto const copyNanos = nanosPerOp(ops, 1, copy);
                if (run >= 0) {
                    encodeSamples.push_back(encodeNanos.front());
                    ratios.push_back(encodeNanos.front() / copyNanos.front());
                }
            }
            morph::bench::Case bench{"ws-frame", "frame encode"};
            bench.param("payload bytes", size).param("mask", maskedName(masked));
            bench.time("time per frame", encodeSamples, "ns");
            bench.time("encode time over copy time", ratios, "ratio");
            bench.count("allocations per frame", allocationsPerOp(encode));
            std::println("encode {:>8} bytes {:<8}: {:>10.0f} ns, {:.2f}x a plain copy", size, maskedName(masked),
                         morph::bench::summarize(encodeSamples).median, morph::bench::summarize(ratios).median);
        }
    }
}

TEST_CASE("ws frame benchmark: decode one frame", "[.benchmark][ws]") {
    for (std::size_t const size : {std::size_t{64}, std::size_t{4096}, std::size_t{65536}, std::size_t{1048576}}) {
        std::string const payload = payloadOf(size);
        auto const ops = opsPerRun(size);
        for (bool const masked : {true, false}) {
            std::string const frame = encodeWsFrame(WsOpcode::kText, payload, masked);
            auto const decode = [&] {
                WsFrameReader reader{masked};
                reader.feed(frame);
                auto extracted = reader.tryExtractFrame();
                if (!extracted || extracted->payload.size() != size) {
                    std::abort();
                }
                sink() += extracted->payload.size();
            };
            auto const samples = nanosPerOp(ops, kRuns, decode);
            morph::bench::Case bench{"ws-frame", "frame decode"};
            bench.param("payload bytes", size).param("mask", maskedName(masked));
            bench.time("time per frame", samples, "ns");
            bench.count("allocations per frame", allocationsPerOp(decode));
            std::println("decode {:>8} bytes {:<8}: {:>10.0f} ns", size, maskedName(masked),
                         morph::bench::summarize(samples).median);
        }
    }
}

TEST_CASE("ws frame benchmark: many frames buffered at once", "[.benchmark][ws]") {
    constexpr std::size_t kPayload = 64;
    std::string const payload = payloadOf(kPayload);
    for (std::size_t const frames : {std::size_t{100}, std::size_t{1000}, std::size_t{10000}}) {
        std::string buffer;
        for (std::size_t i = 0; i < frames; ++i) {
            buffer += encodeWsFrame(WsOpcode::kText, payload, true);
        }
        auto const drain = [&] {
            WsFrameReader reader{true};
            reader.feed(buffer);
            std::size_t drained = 0;
            while (auto extracted = reader.tryExtractFrame()) {
                drained += extracted->payload.size();
            }
            if (drained != frames * kPayload) {
                std::abort();
            }
            sink() += drained;
        };
        auto samples = nanosPerOp(1, frames >= 10000 ? 7 : kRuns, drain);
        for (auto& sample : samples) {
            sample /= static_cast<double>(frames);
        }
        morph::bench::startAllocCount();
        drain();
        auto const counted = morph::bench::stopAllocCount();
        morph::bench::Case bench{"ws-frame", "buffered frames"};
        bench.param("frames", frames).param("payload bytes", kPayload).param("mask", "masked");
        bench.time("time per frame", samples, "ns");
        bench.count("allocations per frame", static_cast<double>(counted.allocations) / static_cast<double>(frames));
        std::println("drain {:>6} frames of {} bytes: {:.0f} ns per frame", frames, kPayload,
                     morph::bench::summarize(samples).median);
    }
}

// Retired instructions per frame: encode and decode of a 64-byte and a 4 KiB payload, masked and not, and the drain of
// 1,000 buffered 64-byte frames. Each region repeats its frame, so the figure is the mean over a batch.
TEST_CASE("ws frame benchmark: instructions per frame", "[.benchmark][ws][instructions]") {
    constexpr std::size_t kBatch = 200;
    for (std::size_t const size : {std::size_t{64}, std::size_t{4096}}) {
        std::string const payload = payloadOf(size);
        for (bool const masked : {true, false}) {
            morph::bench::Case bench{"ws-frame", "instructions per frame"};
            bench.param("payload bytes", size).param("mask", maskedName(masked));
            morph::bench::recordInstructions(bench, "instructions per frame encoded", static_cast<double>(kBatch),
                                             morph::bench::kDefaultInstructionTolerance, [&] {
                                                 for (std::size_t i = 0; i < kBatch; ++i) {
                                                     std::string const out =
                                                         encodeWsFrame(WsOpcode::kText, payload, masked);
                                                     sink() += out.size();
                                                 }
                                             });
            std::string const frame = encodeWsFrame(WsOpcode::kText, payload, masked);
            morph::bench::recordInstructions(bench, "instructions per frame decoded", static_cast<double>(kBatch),
                                             morph::bench::kDefaultInstructionTolerance, [&] {
                                                 for (std::size_t i = 0; i < kBatch; ++i) {
                                                     WsFrameReader reader{masked};
                                                     reader.feed(frame);
                                                     auto extracted = reader.tryExtractFrame();
                                                     if (!extracted || extracted->payload.size() != size) {
                                                         std::abort();
                                                     }
                                                     sink() += extracted->payload.size();
                                                 }
                                             });
        }
    }
    constexpr std::size_t kFrames = 1000;
    constexpr std::size_t kPayload = 64;
    std::string const payload = payloadOf(kPayload);
    std::string buffer;
    for (std::size_t i = 0; i < kFrames; ++i) {
        buffer += encodeWsFrame(WsOpcode::kText, payload, true);
    }
    morph::bench::Case bench{"ws-frame", "instructions per buffered frame"};
    bench.param("frames", kFrames).param("payload bytes", kPayload).param("mask", "masked");
    morph::bench::recordInstructions(bench, "instructions per frame drained", static_cast<double>(kFrames),
                                     morph::bench::kDefaultInstructionTolerance, [&] {
                                         WsFrameReader reader{true};
                                         reader.feed(buffer);
                                         std::size_t drained = 0;
                                         while (auto extracted = reader.tryExtractFrame()) {
                                             drained += extracted->payload.size();
                                         }
                                         if (drained != kFrames * kPayload) {
                                             std::abort();
                                         }
                                         sink() += drained;
                                     });
}
