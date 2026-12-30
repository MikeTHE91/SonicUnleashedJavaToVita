#pragma once

#include <atomic>
#include <cstdint>
#include <memory>
#include <vector>

namespace audio {

class SpinLock {
public:
    void lock() {
        while (flag_.test_and_set(std::memory_order_acquire)) {}
    }
    void unlock() {
        flag_.clear(std::memory_order_release);
    }
private:
    std::atomic_flag flag_ = ATOMIC_FLAG_INIT;
};

struct SpinLockGuard {
    SpinLock& lock;
    explicit SpinLockGuard(SpinLock& l) : lock(l) { lock.lock(); }
    ~SpinLockGuard() { lock.unlock(); }
};

struct MidiEvent {
    uint64_t tick = 0;
    uint8_t status = 0;
    uint8_t data1 = 0;
    uint8_t data2 = 0;
    uint32_t tempoUs = 0; // non-zero for Set Tempo meta event
};

struct MidiTrackData {
    uint16_t ticksPerQuarter = 480;
    std::vector<MidiEvent> events;
    uint64_t totalTicks = 0;
};

class MidiSynth {
public:
    static constexpr int kSampleRate = 44100;
    static constexpr int kMaxVoices = 24;

    MidiSynth();
    ~MidiSynth() = default;

    // Parse SMF (Standard MIDI File) bytes
    static std::shared_ptr<MidiTrackData> parseSmf(const uint8_t* data, size_t size);

    // Play a parsed MIDI sequence (loopCount: -1 = infinite, 1 = once, etc.)
    void play(std::shared_ptr<MidiTrackData> track, int loopCount, int volumePercent);
    void stop();
    void setVolume(int volumePercent); // 0..100
    bool isPlaying() const;

    // Render stereo interleaved 16-bit PCM frames (thread-safe)
    void render(int16_t* stereoOut, int numFrames);

private:
    struct Voice {
        bool active = false;
        bool releasing = false;
        bool isDrum = false;
        uint8_t channel = 0;
        uint8_t note = 0;
        uint8_t program = 0;
        float velocity = 0.0f;
        float freq = 440.0f;
        float phase = 0.0f;
        float phase2 = 0.0f;
        float env = 0.0f;
        float age = 0.0f;
        uint32_t rng = 0x12345678u;
    };

    mutable SpinLock mtx_;
    std::shared_ptr<MidiTrackData> track_;
    size_t eventIdx_ = 0;
    double curTick_ = 0.0;
    double ticksPerSample_ = 0.0;
    uint32_t tempoUs_ = 500000;
    int loopRemaining_ = 1; // -1 infinite
    bool playing_ = false;
    float masterVol_ = 0.8f;

    uint8_t channelProgram_[16]{};
    float channelVol_[16]{};
    float channelPan_[16]{};
    float channelPitchBend_[16]{};
    Voice voices_[kMaxVoices]{};

    void updateTiming();
    void resetChannels();
    void handleEvent(const MidiEvent& ev);
    void noteOn(uint8_t ch, uint8_t note, uint8_t vel);
    void noteOff(uint8_t ch, uint8_t note);
    void allNotesOff();
};

} // namespace audio
