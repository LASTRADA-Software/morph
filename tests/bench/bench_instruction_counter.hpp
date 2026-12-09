// SPDX-License-Identifier: Apache-2.0
//
// A user-space retired-instruction counter for the benchmarks that report instructions. Linux `perf_event_open` with
// `PERF_COUNT_HW_INSTRUCTIONS`, `exclude_kernel` and `inherit`: `inherit` covers only threads created after the
// counter is opened, so a benchmark opens it before it starts its executors. Where the counter cannot be opened (a
// container, a `perf_event_paranoid` above 2, a non-Linux host) `open` returns the reason and the benchmark reports
// the instruction metrics as unavailable rather than as zero.

#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <utility>

#ifdef __linux__
#include <linux/perf_event.h>
#include <sys/ioctl.h>
#include <sys/syscall.h>
#include <unistd.h>

#include <cerrno>
#include <cstring>
#include <format>
#endif

namespace morph::bench {

#ifdef __linux__

/// A user-space retired-instruction counter that follows threads created after
/// it is opened.
class InstructionCounter {
public:
    /// @return The counter, or the reason it could not be opened.
    static std::optional<InstructionCounter> open(std::string& why) {
        perf_event_attr attr{};
        attr.type = PERF_TYPE_HARDWARE;
        attr.size = sizeof(attr);
        attr.config = PERF_COUNT_HW_INSTRUCTIONS;
        attr.disabled = 1;
        attr.inherit = 1;
        attr.exclude_kernel = 1;
        attr.exclude_hv = 1;
        // NOLINTNEXTLINE(cppcoreguidelines-pro-type-vararg)
        long const fd = ::syscall(SYS_perf_event_open, &attr, 0, -1, -1, 0);
        if (fd < 0) {
            // NOLINTNEXTLINE(concurrency-mt-unsafe): called before the benchmark starts any thread.
            why = std::format("perf_event_open(PERF_COUNT_HW_INSTRUCTIONS) failed: {}", std::strerror(errno));
            return std::nullopt;
        }
        return InstructionCounter{static_cast<int>(fd)};
    }

    InstructionCounter(InstructionCounter&& other) noexcept : _fd{std::exchange(other._fd, -1)} {}
    InstructionCounter& operator=(InstructionCounter&&) = delete;
    InstructionCounter(const InstructionCounter&) = delete;
    InstructionCounter& operator=(const InstructionCounter&) = delete;
    ~InstructionCounter() {
        if (_fd >= 0) {
            ::close(_fd);
        }
    }

    void start() const {
        // NOLINTNEXTLINE(cppcoreguidelines-pro-type-vararg)
        ::ioctl(_fd, PERF_EVENT_IOC_RESET, 0);
        // NOLINTNEXTLINE(cppcoreguidelines-pro-type-vararg)
        ::ioctl(_fd, PERF_EVENT_IOC_ENABLE, 0);
    }

    /// @return Instructions retired since `start()`, over this thread and
    ///         every thread it spawned after the counter was opened.
    [[nodiscard]] std::uint64_t stop() const {
        // NOLINTNEXTLINE(cppcoreguidelines-pro-type-vararg)
        ::ioctl(_fd, PERF_EVENT_IOC_DISABLE, 0);
        std::uint64_t value = 0;
        if (::read(_fd, &value, sizeof(value)) != static_cast<ssize_t>(sizeof(value))) {
            return 0;
        }
        return value;
    }

private:
    explicit InstructionCounter(int fd) : _fd{fd} {}
    int _fd;
};

#else

class InstructionCounter {
public:
    static std::optional<InstructionCounter> open(std::string& why) {
        why = "hardware instruction counters are only read on Linux";
        return std::nullopt;
    }
    void start() const {}
    [[nodiscard]] std::uint64_t stop() const { return 0; }
};

#endif

}  // namespace morph::bench
