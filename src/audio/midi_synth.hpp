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
    uint32_t tempoUs = 0;
};

struct MidiTrackData {
    uint16_t ticksPerQuarter = 480;
    std::vector<MidiEvent> events;
    uint64_t totalTicks = 0;
};

// Compact Banked General MIDI Wavetable Synthesizer (~32 KB RAM, zero .sf2 bloat)
class MidiSynth {
public:
    static constexpr int kSampleRate = 44100;
    static constexpr int kMaxVoices = 32;
    static constexpr int kTableSize = 512;
    static constexpr int kNumWaveBanks = 8;

    MidiSynth();
    ~MidiSynth() = default;

    static std::shared_ptr<MidiTrackData> parseSmf(const uint8_t* data, size_t size);

    void play(std::shared_ptr<MidiTrackData> track, int loopCount, int volumePercent);
    void stop();
    void setVolume(int volumePercent); // 0..100
    bool isPlaying() const;

    void render(int16_t* stereoOut, int numFrames);

private:
    enum EnvStage : uint8_t {
        ENV_ATTACK = 0,
        ENV_DECAY = 1,
        ENV_SUSTAIN = 2,
        ENV_RELEASE = 3
    };

    struct PatchDef {
        uint8_t waveBank;
        float attackSec;
        float decaySec;
        float sustainLvl;
        float releaseSec;
        float detuneRatio;
        float filterCutoff; // 0.05..1.0 one-pole LP coeff
        float vibratoDepth;
        float gain;
    };

    struct Voice {
        bool active = false;
        bool isDrum = false;
        EnvStage stage = ENV_ATTACK;
        uint8_t channel = 0;
        uint8_t note = 0;
        uint8_t program = 0;
        PatchDef patch{};
        float velocity = 0.0f;
        float freq = 440.0f;
        float phase = 0.0f;
        float phase2 = 0.0f;
        float env = 0.0f;
        float age = 0.0f;
        float lpState = 0.0f;
        uint32_t rng = 0x12345678u;
    };

    mutable SpinLock mtx_;
    std::shared_ptr<MidiTrackData> track_;
    size_t eventIdx_ = 0;
    double curTick_ = 0.0;
    double ticksPerSample_ = 0.0;
    uint32_t tempoUs_ = 500000;
    int loopRemaining_ = 1;
    bool playing_ = false;
    float masterVol_ = 0.85f;

    // Precomputed compact GM harmonic wavetables (8 x 512 floats = 16 KB)
    float waveTables_[kNumWaveBanks][kTableSize]{};

    uint8_t channelProgram_[16]{};
    float channelVol_[16]{};
    float channelExpr_[16]{};
    float channelPan_[16]{};
    float channelPitchBend_[16]{};
    float channelMod_[16]{};
    Voice voices_[kMaxVoices]{};

    // Compact stereo delay/ambience buffer (1024 stereo samples = 8 KB)
    static constexpr int kDelayLen = 1024;
    float delayL_[kDelayLen]{};
    float delayR_[kDelayLen]{};
    int delayPos_ = 0;

    void initWaveTables();
    PatchDef getPatchForProgram(uint8_t program) const;
    inline float sampleTable(uint8_t bank, float phase) const;
    void updateTiming();
    void resetChannels();
    void handleEvent(const MidiEvent& ev);
    void noteOn(uint8_t ch, uint8_t note, uint8_t vel);
    void noteOff(uint8_t ch, uint8_t note);
    void allNotesOff();
};

} // namespace audio
