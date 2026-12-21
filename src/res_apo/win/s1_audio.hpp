#pragma once
// Finds the one endpoint named on the command line, plays a test tone on it and measures what
// comes out of the capture side. Every audio call has a time limit: with a hung audio service
// or driver they may never return.

#include "s1_env.hpp"

#include <windows.h>

#include <atomic>
#include <memory>
#include <string>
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
// False if Windows did not answer in time.
bool list_endpoints(Flow flow, std::vector<Endpoint>& out);

// `selector` must be the full name, the description or the endpoint ID of exactly one active
// device. Positions and "default" are not accepted: they can change between two commands.
bool find_endpoint(Flow flow, const std::wstring& selector, Endpoint& out);

enum class StreamKind { normal, communications, raw };
const wchar_t* stream_name(StreamKind k);

// Plays 1 kHz at -12 dBFS peak in shared mode until stop(), recording from `capture`.
class Tone {
public:
    ~Tone();
    // Returns once audio runs, it failed, or a call did not return within 30 s.
    bool start(const Endpoint& render, const Endpoint& capture, StreamKind kind);
    void stop();
    bool running() const { return s_->state.load() == State::running; }
    bool hung() const { return hung_; } // a call never returned; audio needs a service restart
    unsigned long long frames_played() const { return s_->played.load(); }
    const std::wstring& error() const { return error_; } // after start() failed or stop()
    // Lets it play long enough to measure, then stops. False if anything failed.
    bool play_and_measure(const std::atomic<bool>* cancel = nullptr);
    // Median level of the last second recorded, relative to the tone as played, in dB.
    double level_db() const { return s_->level_db; }
    size_t frames_recorded() const { return s_->recorded; }
    int dropouts() const { return s_->blocks_off; } // of 100 blocks, how many were more than 1 dB off

private:
    enum class State { idle, starting, running, stopped };
    // Owned by the audio thread too: it may outlive this object if a call hangs.
    struct Stream {
        std::atomic<State> state{State::idle};
        std::atomic<bool> stop{false};
        std::atomic<const wchar_t*> doing{L""}; // the call in progress
        std::atomic<unsigned long long> played{0};
        std::atomic<size_t> recorded{0};
        std::atomic<size_t> second{0}; // frames per second of the recording
        // Read by the owner only after the thread has ended.
        std::wstring error;
        double level_db = 0;
        int blocks_off = 0;
    };
    static void run(Stream& s, const std::wstring& render_id, const std::wstring& capture_id, StreamKind kind);
    void give_up(DWORD limit_ms);
    std::shared_ptr<Stream> s_ = std::make_shared<Stream>();
    Worker worker_;
    std::wstring error_;
    bool hung_ = false;
};

// Read-only questions to the driver: which processing modes and how many streams its pins
// accept, and whether it offers hardware offload. Decides where Windows can put an EFX.
void probe_driver(const Endpoint& render);

} // namespace res::s1
