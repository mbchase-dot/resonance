#pragma once
// Finds the one endpoint named on the command line, plays a test tone on it and measures what
// comes out of the capture side.

#include <windows.h>

#include <atomic>
#include <string>
#include <thread>
#include <vector>

namespace res::s1 {

struct Endpoint {
    std::wstring id;          // "{0.0.0.00000000}.{guid}"
    std::wstring name;        // "CABLE Input (VB-Audio Virtual Cable)"
    std::wstring description; // "CABLE Input"
    bool is_default = false;
    std::wstring guid() const; // the part after the last dot
};

enum class Flow { render, capture };
std::vector<Endpoint> list_endpoints(Flow flow);

// `selector` must be the full name, the description or the endpoint ID of exactly one active
// device. Positions and "default" are not accepted: they can change between two commands.
bool find_endpoint(Flow flow, const std::wstring& selector, Endpoint& out);

enum class StreamKind { normal, communications, raw };
const wchar_t* stream_name(StreamKind k);

// Plays 1 kHz at -12 dBFS peak in shared mode until stop(), recording from `capture`.
class Tone {
public:
    ~Tone();
    bool start(const Endpoint& render, const Endpoint& capture, StreamKind kind); // returns once audio runs or it failed
    void stop();
    bool running() const { return state_.load() == State::running; }
    unsigned long long frames_played() const { return played_.load(); }
    const std::wstring& error() const { return error_; } // after start() failed or stop()
    // Lets it play long enough to measure, then stops. False if anything failed.
    bool play_and_measure(const std::atomic<bool>* cancel = nullptr);
    // Median level of the last second recorded, relative to the tone as played, in dB.
    double level_db() const { return level_db_; }
    size_t frames_recorded() const { return recorded_; }
    int dropouts() const { return blocks_off_; } // of 100 blocks, how many were more than 1 dB off

private:
    enum class State { starting, running, stopped };
    void run(std::wstring render_id, std::wstring capture_id, StreamKind kind);
    std::thread thread_;
    std::atomic<State> state_{State::stopped};
    std::atomic<bool> stop_{false};
    std::atomic<unsigned long long> played_{0};
    std::wstring error_;
    double level_db_ = 0;
    int blocks_off_ = 0;
    std::atomic<size_t> recorded_{0};
    std::atomic<size_t> second_{0}; // frames per second of the recording
};

// Read-only questions to the driver: which processing modes and how many streams its pins
// accept, and whether it offers hardware offload. Decides where Windows can put an EFX.
void probe_driver(const Endpoint& render);

} // namespace res::s1
