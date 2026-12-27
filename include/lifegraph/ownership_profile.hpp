#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <locale>
#include <map>
#include <mutex>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace lifegraph {

// Manual observations only. No memory allocation, ref-count or synchronization
// of the observed object is performed by these methods. Record each allocation
// once, even when reusing an address. Labels must be UTF-8. pin/drop count
// additional explicit holds, not the initial lifetime delimited by alloc/free.
class OwnershipProfile {
    using Clock = std::chrono::steady_clock;
    enum Op { Alloc, Use, Escape, Free, Pin, Drop, Count };
    static constexpr std::array<const char*, Count> names{
        "alloc", "use", "escape", "free", "pin", "drop"};
    using Counts = std::array<std::size_t, Count>;

    struct Record {
        std::string label;
        std::size_t size, align;
        std::size_t pins = 0, peak = 0;
        bool live = true;
    };
    struct Event {
        Op op;
        std::size_t index;
        std::int64_t ns;
        std::uint64_t thread;
        std::size_t pins;
    };

    // Numeric identities remain distinct even if a thread id or a profile's
    // stack address is recycled between observations.
    inline static std::atomic<std::uint64_t> next_profile{1}, next_thread{1};
    const std::uint64_t identity = next_profile.fetch_add(1, std::memory_order_relaxed);
    const Clock::time_point start = Clock::now();
    mutable std::mutex mutex;
    std::vector<Record> records;
    std::vector<Event> log;

public:
    class Generation {
        friend class OwnershipProfile;
        std::uint64_t profile;
        std::size_t index;
        Generation(std::uint64_t p, std::size_t i) : profile(p), index(i) {}
    };

    [[nodiscard]] Generation alloc(std::string_view label, std::size_t size, std::size_t align) {
        if (!size || !align || (align & (align - 1)))
            throw std::invalid_argument("expected nonzero size and power-of-two alignment");
        std::lock_guard guard(mutex);
        auto index = records.size();
        records.push_back({std::string(label), size, align});
        try {
            append(Alloc, index, 0);
        } catch (...) {
            records.pop_back();
            throw;
        }
        return Generation(identity, index);
    }

    void use(Generation g) { observe(Use, g); }
    void escape(Generation g) { observe(Escape, g); }
    void free(Generation g) { observe(Free, g); }
    void pin(Generation g) { observe(Pin, g); }
    void drop(Generation g) { observe(Drop, g); }

    // Snapshot may include live objects. For region planning, take the
    // snapshot after the last free and pass just {"events": ...}.
    [[nodiscard]] std::string json() const {
        std::vector<Record> objects;
        std::vector<Event> events;
        {
            std::lock_guard guard(mutex);
            objects = records;
            events = log;
        }
        std::ostringstream out;
        out.exceptions(std::ios::badbit | std::ios::failbit);
        out.imbue(std::locale::classic());
        std::map<std::uint64_t, Counts> threads;
        std::vector<Counts> counts(objects.size());
        Counts totals{};
        out << R"({"events":[)";
        bool comma = false;
        for (const auto& e : events) {
            ++threads[e.thread][e.op];
            ++counts[e.index][e.op];
            ++totals[e.op];
            if (e.op == Pin || e.op == Drop) continue;
            if (comma) out << ',';
            comma = true;
            event_fields(out, e);
            if (e.op == Alloc) {
                const auto& r = objects[e.index];
                out << R"(,"size":)" << r.size << R"(,"align":)" << r.align;
            }
            out << '}';
        }
        out << R"(],"stats":{"clock":"steady_ns","totals":)";
        counters(out, totals);
        out << R"(,"threads":[)";
        comma = false;
        for (const auto& [id, values] : threads) {
            if (comma) out << ',';
            comma = true;
            out << R"({"id":)" << id << R"(,"counts":)";
            counters(out, values);
            out << '}';
        }
        out << R"(],"generations":[)";
        for (std::size_t i = 0; i < objects.size(); ++i) {
            if (i) out << ',';
            const auto& r = objects[i];
            out << R"({"id":"g)" << i+1 << R"(","label":)";
            quote(out, r.label);
            out << R"(,"live":)" << (r.live ? "true" : "false")
                << R"(,"pins":)" << r.pins << R"(,"peak_pins":)" << r.peak
                << R"(,"counts":)";
            counters(out, counts[i]);
            out << '}';
        }
        out << R"(],"timeline":[)";
        comma = false;
        for (const auto& e : events) {
            if (comma) out << ',';
            comma = true;
            event_fields(out, e);
            out << R"(,"thread":)" << e.thread << R"(,"pins":)" << e.pins << '}';
        }
        out << "]}}";
        return out.str();
    }

private:
    // Called with mutex held so that timestamps follow log order.
    void append(Op op, std::size_t index, std::size_t pins) {
        thread_local const auto thread = next_thread.fetch_add(1, std::memory_order_relaxed);
        auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now()-start);
        log.push_back({op, index, ns.count(), thread, pins});
    }

    void observe(Op op, Generation g) {
        std::lock_guard guard(mutex);
        if (g.profile != identity || g.index >= records.size())
            throw std::invalid_argument("foreign generation");
        auto& r = records[g.index];
        if (!r.live) throw std::logic_error("generation was freed");
        auto pins = r.pins;
        if (op == Drop && !pins) throw std::logic_error("unmatched drop");
        if (op == Free && pins) throw std::logic_error("free with outstanding pins");
        if (op == Pin) ++pins;
        if (op == Drop) --pins;
        append(op, g.index, pins);
        r.pins = pins;
        r.peak = std::max(r.peak, pins);
        if (op == Free) r.live = false;
    }

    static void event_fields(std::ostream& out, const Event& e) {
        out << R"({"op":")" << names[e.op] << R"(","id":"g)" << e.index+1
            << R"(","t":)" << e.ns;
    }

    static void counters(std::ostream& out, const Counts& values) {
        out << '{';
        for (std::size_t i = 0; i < Count; ++i) {
            if (i) out << ',';
            out << '"' << names[i] << R"(":)" << values[i];
        }
        out << '}';
    }

    static void quote(std::ostream& out, std::string_view label) {
        constexpr char hex[] = "0123456789abcdef";
        out << '"';
        for (unsigned char c : label) {
            if (c < 32) out << "\\u00" << hex[c >> 4] << hex[c & 15];
            else if (c == '"' || c == '\\') out << '\\' << c;
            else out << c;
        }
        out << '"';
    }
};

} // namespace lifegraph
