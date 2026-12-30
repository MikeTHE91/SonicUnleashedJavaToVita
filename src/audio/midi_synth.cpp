#include "midi_synth.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace audio {

namespace {

constexpr float kTwoPi = 6.28318530718f;

uint16_t readU16BE(const uint8_t* p) {
    return static_cast<uint16_t>((p[0] << 8) | p[1]);
}

uint32_t readU32BE(const uint8_t* p) {
    return (static_cast<uint32_t>(p[0]) << 24) |
           (static_cast<uint32_t>(p[1]) << 16) |
           (static_cast<uint32_t>(p[2]) << 8) |
           static_cast<uint32_t>(p[3]);
}

uint32_t readVarLen(const uint8_t* data, size_t size, size_t& pos) {
    uint32_t val = 0;
    for (int i = 0; i < 4 && pos < size; ++i) {
        uint8_t b = data[pos++];
        val = (val << 7) | (b & 0x7Fu);
        if ((b & 0x80u) == 0) break;
    }
    return val;
}

float midiNoteToFreq(int note) {
    return 440.0f * std::pow(2.0f, (note - 69) / 12.0f);
}

inline float fastNoise(uint32_t& state) {
    state = state * 1664525u + 1013904223u;
    return static_cast<float>(static_cast<int32_t>(state)) * (1.0f / 2147483648.0f);
}

} // namespace

MidiSynth::MidiSynth() {
    resetChannels();
}

std::shared_ptr<MidiTrackData> MidiSynth::parseSmf(const uint8_t* data, size_t size) {
    if (!data || size < 14) return nullptr;
    if (std::memcmp(data, "MThd", 4) != 0) return nullptr;

    uint32_t hdrLen = readU32BE(data + 4);
    if (hdrLen < 6 || 8 + hdrLen > size) return nullptr;

    uint16_t numTracks = readU16BE(data + 10);
    uint16_t division = readU16BE(data + 12);

    auto out = std::make_shared<MidiTrackData>();
    out->ticksPerQuarter = (division & 0x8000u) ? 480 : std::max<uint16_t>(1, division);

    size_t pos = 8 + hdrLen;
    for (uint16_t t = 0; t < numTracks && pos + 8 <= size; ++t) {
        if (std::memcmp(data + pos, "MTrk", 4) != 0) break;
        uint32_t trkLen = readU32BE(data + pos + 4);
        pos += 8;
        size_t trkEnd = std::min(size, pos + trkLen);

        uint64_t tick = 0;
        uint8_t runningStatus = 0;
        while (pos < trkEnd) {
            uint32_t delta = readVarLen(data, trkEnd, pos);
            tick += delta;
            if (pos >= trkEnd) break;

            uint8_t b = data[pos];
            uint8_t status = 0;
            if (b & 0x80u) {
                status = b;
                pos++;
                if (status < 0xF0u) runningStatus = status;
            } else {
                status = runningStatus;
            }

            if (status == 0xFFu) {
                if (pos >= trkEnd) break;
                uint8_t metaType = data[pos++];
                uint32_t len = readVarLen(data, trkEnd, pos);
                if (metaType == 0x51u && len == 3 && pos + 3 <= trkEnd) {
                    MidiEvent ev{};
                    ev.tick = tick;
                    ev.status = 0xFFu;
                    ev.tempoUs = (static_cast<uint32_t>(data[pos]) << 16) |
                                 (static_cast<uint32_t>(data[pos + 1]) << 8) |
                                 static_cast<uint32_t>(data[pos + 2]);
                    out->events.push_back(ev);
                }
                pos = std::min(trkEnd, pos + len);
            } else if (status == 0xF0u || status == 0xF7u) {
                uint32_t len = readVarLen(data, trkEnd, pos);
                pos = std::min(trkEnd, pos + len);
            } else {
                uint8_t hi = status & 0xF0u;
                MidiEvent ev{};
                ev.tick = tick;
                ev.status = status;
                if (hi == 0xC0u || hi == 0xD0u) {
                    if (pos < trkEnd) ev.data1 = data[pos++];
                    out->events.push_back(ev);
                } else if (hi >= 0x80u && hi <= 0xE0u) {
                    if (pos < trkEnd) ev.data1 = data[pos++];
                    if (pos < trkEnd) ev.data2 = data[pos++];
                    out->events.push_back(ev);
                } else {
                    break;
                }
            }
        }
        if (tick > out->totalTicks) out->totalTicks = tick;
        pos = trkEnd;
    }

    std::stable_sort(out->events.begin(), out->events.end(),
                     [](const MidiEvent& a, const MidiEvent& b) { return a.tick < b.tick; });
    return out;
}

void MidiSynth::resetChannels() {
    for (int i = 0; i < 16; ++i) {
        channelProgram_[i] = 0;
        channelVol_[i] = 0.85f;
        channelPan_[i] = 0.5f;
        channelPitchBend_[i] = 1.0f;
    }
    allNotesOff();
}

void MidiSynth::allNotesOff() {
    for (auto& v : voices_) {
        v.active = false;
        v.releasing = false;
        v.env = 0.0f;
    }
}

void MidiSynth::updateTiming() {
    uint16_t tpq = track_ ? track_->ticksPerQuarter : 480;
    double secPerBeat = static_cast<double>(tempoUs_) * 1e-6;
    double ticksPerSec = static_cast<double>(tpq) / std::max(0.01, secPerBeat);
    ticksPerSample_ = ticksPerSec / static_cast<double>(kSampleRate);
}

void MidiSynth::play(std::shared_ptr<MidiTrackData> track, int loopCount, int volumePercent) {
    SpinLockGuard lock(mtx_);
    track_ = std::move(track);
    eventIdx_ = 0;
    curTick_ = 0.0;
    tempoUs_ = 500000;
    loopRemaining_ = loopCount;
    masterVol_ = std::clamp(volumePercent, 0, 100) / 100.0f;
    resetChannels();
    updateTiming();
    playing_ = (track_ != nullptr && !track_->events.empty());
}

void MidiSynth::stop() {
    SpinLockGuard lock(mtx_);
    playing_ = false;
    allNotesOff();
}

void MidiSynth::setVolume(int volumePercent) {
    SpinLockGuard lock(mtx_);
    masterVol_ = std::clamp(volumePercent, 0, 100) / 100.0f;
}

bool MidiSynth::isPlaying() const {
    SpinLockGuard lock(mtx_);
    return playing_;
}

void MidiSynth::noteOn(uint8_t ch, uint8_t note, uint8_t vel) {
    if (vel == 0) {
        noteOff(ch, note);
        return;
    }
    // Find free or quietest voice
    int slot = -1;
    float minEnv = 999.0f;
    for (int i = 0; i < kMaxVoices; ++i) {
        if (!voices_[i].active) {
            slot = i;
            break;
        }
        if (voices_[i].env < minEnv) {
            minEnv = voices_[i].env;
            slot = i;
        }
    }
    if (slot < 0) slot = 0;

    Voice& v = voices_[slot];
    v.active = true;
    v.releasing = false;
    v.isDrum = (ch == 9);
    v.channel = ch;
    v.note = note;
    v.program = channelProgram_[ch];
    v.velocity = (vel / 127.0f) * channelVol_[ch];
    v.freq = midiNoteToFreq(note);
    v.phase = 0.0f;
    v.phase2 = 0.0f;
    v.env = 1.0f;
    v.age = 0.0f;
    v.rng = 0x9E3779B9u ^ (note * 2654435761u) ^ (slot * 97u);
}

void MidiSynth::noteOff(uint8_t ch, uint8_t note) {
    for (auto& v : voices_) {
        if (v.active && !v.isDrum && v.channel == ch && v.note == note) {
            v.releasing = true;
        }
    }
}

void MidiSynth::handleEvent(const MidiEvent& ev) {
    if (ev.status == 0xFFu) {
        if (ev.tempoUs > 0) {
            tempoUs_ = ev.tempoUs;
            updateTiming();
        }
        return;
    }
    uint8_t type = ev.status & 0xF0u;
    uint8_t ch = ev.status & 0x0Fu;
    switch (type) {
        case 0x80u:
            noteOff(ch, ev.data1);
            break;
        case 0x90u:
            noteOn(ch, ev.data1, ev.data2);
            break;
        case 0xB0u: // Control change
            if (ev.data1 == 7) {
                channelVol_[ch] = ev.data2 / 127.0f;
            } else if (ev.data1 == 10) {
                channelPan_[ch] = ev.data2 / 127.0f;
            } else if (ev.data1 == 120 || ev.data1 == 123) {
                for (auto& v : voices_) {
                    if (v.channel == ch) v.releasing = true;
                }
            }
            break;
        case 0xC0u: // Program change
            channelProgram_[ch] = ev.data1;
            break;
        case 0xE0u: { // Pitch bend
            int bend = ((ev.data2 << 7) | ev.data1) - 8192;
            channelPitchBend_[ch] = std::pow(2.0f, (bend / 8192.0f) * (2.0f / 12.0f));
            break;
        }
        default:
            break;
    }
}

void MidiSynth::render(int16_t* stereoOut, int numFrames) {
    SpinLockGuard lock(mtx_);
    if (!playing_ && masterVol_ <= 0.0f) {
        std::memset(stereoOut, 0, sizeof(int16_t) * numFrames * 2);
        return;
    }

    constexpr float invSr = 1.0f / static_cast<float>(kSampleRate);

    for (int f = 0; f < numFrames; ++f) {
        if (playing_ && track_) {
            while (eventIdx_ < track_->events.size() &&
                   static_cast<double>(track_->events[eventIdx_].tick) <= curTick_) {
                handleEvent(track_->events[eventIdx_++]);
            }
            curTick_ += ticksPerSample_;

            if (eventIdx_ >= track_->events.size() && curTick_ >= static_cast<double>(track_->totalTicks)) {
                if (loopRemaining_ < 0 || loopRemaining_ > 1) {
                    if (loopRemaining_ > 1) loopRemaining_--;
                    eventIdx_ = 0;
                    curTick_ = 0.0;
                    allNotesOff();
                } else {
                    playing_ = false;
                    allNotesOff();
                }
            }
        }

        float mixL = 0.0f;
        float mixR = 0.0f;

        for (auto& v : voices_) {
            if (!v.active) continue;

            float sample = 0.0f;
            v.age += invSr;

            if (v.isDrum) {
                // Percussion synthesis by GM drum note
                if (v.note == 35 || v.note == 36) {
                    // Kick drum: pitch-swept sine
                    float kFreq = 48.0f + 130.0f * std::exp(-v.age * 36.0f);
                    v.phase += kFreq * invSr;
                    if (v.phase >= 1.0f) v.phase -= 1.0f;
                    sample = std::sin(v.phase * kTwoPi) * 1.4f;
                    v.env *= 0.99935f;
                } else if (v.note == 38 || v.note == 40) {
                    // Snare drum: tonal body + filtered noise
                    v.phase += 195.0f * invSr;
                    if (v.phase >= 1.0f) v.phase -= 1.0f;
                    sample = std::sin(v.phase * kTwoPi) * 0.45f + fastNoise(v.rng) * 0.75f;
                    v.env *= 0.99915f;
                } else if (v.note == 42 || v.note == 44 || v.note == 46) {
                    // Hi-hat
                    sample = fastNoise(v.rng) * 0.5f;
                    v.env *= (v.note == 46) ? 0.9995f : 0.9985f;
                } else {
                    // Tom / cymbal / general percussion
                    float tFreq = 110.0f + (v.note % 16) * 28.0f;
                    v.phase += tFreq * invSr;
                    if (v.phase >= 1.0f) v.phase -= 1.0f;
                    sample = std::sin(v.phase * kTwoPi) * 0.5f + fastNoise(v.rng) * 0.35f;
                    v.env *= 0.9992f;
                }
                if (v.env < 0.002f) v.active = false;
            } else {
                float freq = v.freq * channelPitchBend_[v.channel];
                v.phase += freq * invSr;
                if (v.phase >= 1.0f) v.phase -= 1.0f;

                uint8_t family = v.program >> 3;
                if (family == 4) {
                    // Bass (32..39): punchy triangle + sub sine
                    float tri = 4.0f * std::fabs(v.phase - 0.5f) - 1.0f;
                    sample = tri * 0.65f + std::sin(v.phase * kTwoPi) * 0.5f;
                } else if (family == 3 || family == 7 || family == 10) {
                    // Guitar / Brass / Lead synth: bright pulse + saw blend
                    float sq = (v.phase < 0.35f) ? 0.75f : -0.75f;
                    float saw = 2.0f * v.phase - 1.0f;
                    sample = sq * 0.55f + saw * 0.35f;
                } else if (family == 5 || family == 6 || family == 11) {
                    // Strings / Ensemble / Pad: detuned warm saw
                    v.phase2 += (freq * 1.004f) * invSr;
                    if (v.phase2 >= 1.0f) v.phase2 -= 1.0f;
                    sample = ((2.0f * v.phase - 1.0f) + (2.0f * v.phase2 - 1.0f)) * 0.35f;
                } else {
                    // Piano / Organ / Bells: rich FM harmonic sine
                    float s1 = std::sin(v.phase * kTwoPi);
                    float s2 = std::sin(v.phase * kTwoPi * 2.0f) * 0.35f;
                    float s3 = std::sin(v.phase * kTwoPi * 3.0f) * 0.15f;
                    sample = (s1 + s2 + s3) * 0.7f;
                }

                // Envelope decay & release
                if (v.releasing) {
                    v.env *= 0.9985f;
                    if (v.env < 0.002f) v.active = false;
                } else {
                    // Natural instrument decay (strings/organ hold longer, piano/plucks decay)
                    float decay = (family == 5 || family == 6 || family == 2 || family == 10) ? 0.99997f : 0.99990f;
                    v.env *= decay;
                    if (v.env < 0.002f) v.active = false;
                }
            }

            float gain = v.velocity * v.env * 0.18f;
            float pan = channelPan_[v.channel];
            mixL += sample * gain * (1.0f - pan * 0.5f);
            mixR += sample * gain * (0.5f + pan * 0.5f);
        }

        mixL = std::tanh(mixL * masterVol_);
        mixR = std::tanh(mixR * masterVol_);

        stereoOut[f * 2 + 0] = static_cast<int16_t>(std::clamp(mixL, -1.0f, 1.0f) * 30000.0f);
        stereoOut[f * 2 + 1] = static_cast<int16_t>(std::clamp(mixR, -1.0f, 1.0f) * 30000.0f);
    }
}

} // namespace audio
