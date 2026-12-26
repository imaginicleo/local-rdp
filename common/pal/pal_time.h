#pragma once
#include <chrono>
#include <cstdint>

namespace lrdp::pal {

inline uint64_t monotonicTimeUs() {
    using namespace std::chrono;
    return static_cast<uint64_t>(
        duration_cast<microseconds>(steady_clock::now().time_since_epoch()).count()
    );
}

inline uint64_t monotonicTimeMs() {
    return monotonicTimeUs() / 1000ULL;
}

} // namespace lrdp::pal
