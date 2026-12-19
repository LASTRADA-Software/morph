// SPDX-License-Identifier: Apache-2.0

// `net/detail/ws_connection.hpp` on its own: which writes the writer flow makes of a queue of frames, what a write
// that fails leaves behind, and how the read buffer grows. The socket is a recording one, so a write is counted as the
// call it is, not as what a peer happens to read.

#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <core/net/ISocket.hpp>
#include <core/net/NetError.hpp>
#include <cstddef>
#include <expected>
#include <iterator>
#include <memory>
#include <morph/core/io_loop.hpp>
#include <morph/net/detail/ws_connection.hpp>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "../test_support.hpp"

using ::morph::net::detail::enqueueFrame;
using ::morph::net::detail::kWriteChunk;
using ::morph::net::detail::LoopConnection;
using ::morph::net::detail::ReadBuffer;
using namespace std::chrono_literals;

namespace {

/// What a `RecordingSocket` was asked to do; outlives the socket, so a test can read it after a close.
struct Recorded {
    std::vector<std::string> writes;
    /// The write, counted from 0, that goes wrong: it answers @ref shortBy bytes short, or with an error if that is
    /// empty.
    std::optional<std::size_t> failAt;
    std::optional<std::size_t> shortBy;
};

/// A socket whose writes complete at once into a `Recorded`. Nothing is ever readable.
class RecordingSocket : public ::core::net::ISocket {
public:
    explicit RecordingSocket(std::shared_ptr<Recorded> record) : _record{std::move(record)} {}

    [[nodiscard]] ::core::net::IoAwaitable read(std::span<std::byte> /*buffer*/) override {
        return ::core::net::IoAwaitable{::core::net::IoResult{std::size_t{0}}};
    }
    [[nodiscard]] ::core::net::IoAwaitable write(std::span<std::byte const> buffer) override {
        std::vector<std::span<std::byte const>> const one{buffer};
        return writeVectored(one, {});
    }
    [[nodiscard]] ::core::net::IoAwaitable writeVectored(std::span<std::span<std::byte const> const> segments,
                                                         std::shared_ptr<void const> /*keepAlive*/) override {
        std::string bytes;
        for (auto const segment : segments) {
            std::ranges::transform(segment, std::back_inserter(bytes),
                                   [](std::byte value) { return static_cast<char>(value); });
        }
        std::size_t const size = bytes.size();
        bool const failing = _record->failAt == _record->writes.size();
        _record->writes.push_back(std::move(bytes));
        if (!failing) {
            return ::core::net::IoAwaitable{::core::net::IoResult{size}};
        }
        if (_record->shortBy) {
            return ::core::net::IoAwaitable{::core::net::IoResult{size - *_record->shortBy}};
        }
        return ::core::net::IoAwaitable{
            ::core::net::IoResult{std::unexpected(::core::net::makeNetError(::core::net::NetErrorCode::Cancelled))}};
    }
    void close() noexcept override { _closed = true; }
    [[nodiscard]] bool isClosed() const noexcept override { return _closed; }

private:
    std::shared_ptr<Recorded> _record;
    bool _closed{false};
};

/// What a run of the writer left.
struct Outcome {
    std::vector<std::string> writes;
    std::size_t backlog{0};
    bool closed{false};
    int drained{0};
};

/// Queues @p frames in one task, each counted as its own size, and waits until the writer has stopped.
Outcome writeAll(std::vector<std::string> const& frames, Recorded behaviour = {}) {
    ::morph::exec::IoLoop io;
    auto const record = std::make_shared<Recorded>(std::move(behaviour));
    std::shared_ptr<LoopConnection> conn;
    int drained = 0;
    bool queued = true;
    io.runAndWait([&] {
        conn = std::make_shared<LoopConnection>(io.loop(), std::make_unique<RecordingSocket>(record), 5000ms);
        conn->onDrained = [&drained] { ++drained; };
        for (auto const& frame : frames) {
            conn->pending->fetch_add(frame.size());
            queued = enqueueFrame(conn, frame, frame.size()) && queued;
        }
    });
    bool const stopped = ::morph::testing::waitUntil([&] {
        bool writing = true;
        io.runAndWait([&] { writing = conn->writing; });
        return !writing;
    });
    Outcome outcome;
    io.runAndWait([&] {
        outcome = {
            .writes = record->writes, .backlog = conn->pending->load(), .closed = conn->closed, .drained = drained};
        ::morph::net::detail::closeConnection(*conn);
        conn.reset();
    });
    REQUIRE(queued);
    REQUIRE(stopped);
    return outcome;
}

std::string joined(std::vector<std::string> const& parts) {
    std::string all;
    for (auto const& part : parts) {
        all += part;
    }
    return all;
}

std::vector<std::size_t> sizes(std::vector<std::string> const& parts) {
    std::vector<std::size_t> out;
    out.reserve(parts.size());
    for (auto const& part : parts) {
        out.push_back(part.size());
    }
    return out;
}

}  // namespace

// Mutation: set kWriteFrames to 1 (one write per frame: 100 writes).
TEST_CASE("net_writer_gathers_small_frames_into_one_write", "[net][writer]") {
    std::vector<std::string> frames;
    frames.reserve(100);
    for (int i = 0; i < 100; ++i) {
        frames.push_back("frame-" + std::to_string(i) + ";");
    }
    auto const outcome = writeAll(frames);
    // As many frames as one write takes, then the rest.
    CHECK(sizes(outcome.writes) == std::vector<std::size_t>{joined({frames.begin(), frames.begin() + 64}).size(),
                                                            joined({frames.begin() + 64, frames.end()}).size()});
    CHECK(joined(outcome.writes) == joined(frames));
    CHECK(outcome.backlog == 0);
    CHECK_FALSE(outcome.closed);
}

// Mutation: compare with `<` instead of `<=` in takeBatch, or leave the byte bound out.
TEST_CASE("net_writer_never_writes_more_than_a_chunk_at_once", "[net][writer]") {
    std::size_t const half = kWriteChunk / 2;
    // Two halves fill a chunk exactly; with one byte more they do not fit.
    CHECK(sizes(writeAll({std::string(half, 'a'), std::string(half, 'b')}).writes) ==
          std::vector<std::size_t>{kWriteChunk});
    CHECK(sizes(writeAll({std::string(half, 'a'), std::string(half + 1, 'b')}).writes) ==
          std::vector<std::size_t>{half, half + 1});

    // A frame larger than a chunk goes alone, a chunk at a time, in order among its neighbours.
    std::string large;
    for (std::size_t i = 0; i < (2 * kWriteChunk) + 10; ++i) {
        large.push_back(static_cast<char>('a' + static_cast<char>(i % 23)));
    }
    std::vector<std::string> const frames{"before", large, "after"};
    auto const outcome = writeAll(frames);
    CHECK(sizes(outcome.writes) == std::vector<std::size_t>{6, kWriteChunk, kWriteChunk, 10, 5});
    CHECK(joined(outcome.writes) == joined(frames));
    CHECK(outcome.backlog == 0);
}

// Mutation: release only the first frame's count after a gathered write.
TEST_CASE("net_writer_reports_one_drain_for_a_gathered_backlog", "[net][writer]") {
    // 300 KiB in frames of 1 KiB: the backlog crosses the low mark once on its way to zero, inside a gathered write.
    std::vector<std::string> const frames(300, std::string(1024, 'x'));
    auto const outcome = writeAll(frames);
    CHECK(outcome.writes.size() == 5);
    CHECK(outcome.backlog == 0);
    CHECK(outcome.drained == 1);
}

// Mutation: leave out the release of the batch a failed write carried, or accept a short write.
TEST_CASE("net_writer_closes_on_a_failed_write_and_releases_every_frame", "[net][writer]") {
    std::vector<std::string> const frames(200, std::string(100, 'y'));
    for (auto const& shortBy : {std::optional<std::size_t>{}, std::optional<std::size_t>{1}}) {
        INFO("short write: " << shortBy.has_value());
        // The second of four writes fails: its own frames and those still queued must leave the backlog.
        auto const outcome = writeAll(frames, {.writes = {}, .failAt = 1, .shortBy = shortBy});
        CHECK(outcome.writes.size() == 2);
        CHECK(outcome.closed);
        CHECK(outcome.backlog == 0);
        CHECK(outcome.drained == 0);
    }
}

// Mutation: grow on every read (an idle connection then holds the largest buffer), or never.
TEST_CASE("net_read_buffer_grows_only_after_a_read_that_filled_it", "[net][reader]") {
    ReadBuffer buffer;
    auto const space = buffer.space();
    REQUIRE(space.size() == ReadBuffer::kInitialSize);
    std::ranges::fill(space, std::byte{'z'});
    CHECK(buffer.received(3) == "zzz");
    CHECK(buffer.space().size() == ReadBuffer::kInitialSize);
    CHECK(buffer.received(ReadBuffer::kInitialSize - 1).size() == ReadBuffer::kInitialSize - 1);
    CHECK(buffer.space().size() == ReadBuffer::kInitialSize);

    std::size_t expected = ReadBuffer::kInitialSize;
    while (expected < ReadBuffer::kMaxSize) {
        CHECK(buffer.received(expected).size() == expected);
        expected *= 2;
        CHECK(buffer.space().size() == expected);
        // Asked again with no read in between, it does not grow further.
        CHECK(buffer.space().size() == expected);
    }
    // At the bound a full read changes nothing.
    CHECK(buffer.received(ReadBuffer::kMaxSize).size() == ReadBuffer::kMaxSize);
    CHECK(buffer.space().size() == ReadBuffer::kMaxSize);
}
