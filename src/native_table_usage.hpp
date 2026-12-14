#pragma once
#include <cstddef>
#include <string>

namespace evrm {
using NativeTableLog = void (*)(const std::string&) noexcept;

// The owning registry serializes each update and report. Only a capacity
// rejection or an explicit device-teardown summary formats a log line.
struct NativeTableUsage {
    const char* name;
    std::size_t limit;
    std::size_t peak = 0;
    bool reported_full = false;

    void observed(std::size_t live) noexcept {
        if (live > peak) peak = live;
    }
    void log_peak(NativeTableLog log) const noexcept {
        report(log, "native-table.high-water");
    }
    // Call after retiring a reused handle, before inserting its new identity.
    bool has_room(std::size_t live, NativeTableLog log) noexcept {
        if (live < limit) return true;
        observed(live);
        log_full(log);
        return false;
    }
private:
    void log_full(NativeTableLog log) noexcept {
        if (!reported_full) {
            reported_full = true;
            report(log, "native-table.capacity");
        }
    }
    void report(NativeTableLog log, const char* event) const noexcept {
        if (!log) return;
        try {
            log(std::string(event) + " table=" + name + " peak=" +
                std::to_string(peak) + " limit=" + std::to_string(limit));
        } catch (...) {}
    }
};
}
