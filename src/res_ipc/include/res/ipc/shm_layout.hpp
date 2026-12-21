#pragma once
// Shared-memory section layout, version 1 (architecture section 5).
// One section per endpoint: name "Global\Resonance.<endpoint-id-hash>".
// Every field is fixed-size and trivially copyable; never put pointers here.

#include <atomic>
#include <cstdint>

#include "res/dsp/spsc_ring.hpp"

namespace res::ipc {

inline constexpr std::uint32_t kMagic = 0x5245534Fu; // "RESO"
inline constexpr std::uint32_t kLayoutVersion = 1;
inline constexpr std::uint32_t kMaxMeterChannels = 8;
inline constexpr std::uint32_t kMaxRackSlots = 16;

struct ParamMessage {
    std::uint32_t target;   // 0 = global, else rack slot index + 1
    std::uint32_t param_id;
    double value;
    float ramp_ms;          // <0 means use the parameter's default smoothing
    std::uint32_t reserved;
};

struct Header {
    std::uint32_t magic;
    std::uint32_t layout_version;
    std::uint32_t section_bytes;
    std::uint32_t reserved;
    char endpoint_id_hash[64]; // hex, NUL-terminated
};

// Seqlock: writer bumps seq to odd, writes, bumps to even. Readers retry on odd/changed seq.
struct ConfigGeneration {
    std::atomic<std::uint32_t> seq;
    std::uint32_t generation;       // bumped when a new compiled snapshot file is ready
    char snapshot_file[260];        // file name under %ProgramData%\Resonance\snapshots
    std::uint32_t global_bypass;    // 1 = bit-identical passthrough
};

struct Meters {
    std::atomic<std::uint32_t> seq;
    float peak_db[kMaxMeterChannels];
    float rms_db[kMaxMeterChannels];
    float limiter_gain_reduction_db;
    float slot_avg_us[kMaxRackSlots];
    float slot_peak_us[kMaxRackSlots];
};

struct Status {
    std::atomic<std::uint64_t> heartbeat_ms; // APO's last control-thread tick (monotonic)
    std::atomic<std::uint32_t> sample_rate;
    std::atomic<std::uint32_t> block_frames;
    std::atomic<std::uint32_t> xruns;
    std::atomic<std::uint32_t> stream_active;
};

struct SharedSection {
    Header header;
    dsp::SpscRing<ParamMessage, 2048> params; // UI -> APO
    ConfigGeneration config;
    Meters meters;                             // APO -> UI
    Status status;                             // APO -> UI
};

static_assert(std::atomic<std::uint64_t>::is_always_lock_free, "shm atomics must be lock-free");
static_assert(sizeof(ParamMessage) == 24);

} // namespace res::ipc
