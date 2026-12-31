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
    initWaveTables();
    resetChannels();
}

void MidiSynth::initWaveTables() {
    // Bank 0: Grand Piano / Acoustic (rich natural harmonic rolloff)
    // Bank 1: Electric Piano / Bell / Chromatic (bell-like FM harmonics)
    // Bank 2: Rock Guitar / Overdrive (bright odd+even harmonics with soft clip)
    // Bank 3: Slap / Electric Bass (punchy fundamental + 2nd/3rd harmonics)
    // Bank 4: Orchestral Strings / Ensemble (band-limited warm saw)
    // Bank 5: Brass / Horns (strong odd harmonics + bright 3rd/5th)
    // Bank 6: Lead Synth / Square-Pulse (hollow retro-modern pulse)
    // Bank 7: Organ / Woodwind / Flute (clean drawbar harmonics)
    for (int i = 0; i < kTableSize; ++i) {
        float t = static_cast<float>(i) / static_cast<float>(kTableSize);
        float w = t * kTwoPi;

        // 0: Piano
        float piano = 0.0f;
        const float pH[6] = {1.0f, 0.45f, 0.25f, 0.14f, 0.08f, 0.04f};
        for (int h = 0; h < 6; ++h) piano += pH[h] * std::sin(w * (h + 1));
        waveTables_[0][i] = piano * 0.62f;

        // 1: E-Piano / Bell
        float bell = std::sin(w) + 0.35f * std::sin(w * 2.0f) + 0.22f * std::sin(w * 4.0f) + 0.12f * std::sin(w * 7.0f);
        waveTables_[1][i] = bell * 0.60f;

        // 2: Rock Guitar / Overdrive
        float gtr = 0.0f;
        for (int h = 1; h <= 9; ++h) gtr += (1.0f / std::pow(static_cast<float>(h), 0.72f)) * std::sin(w * h);
        waveTables_[2][i] = std::tanh(gtr * 0.85f);

        // 3: Punchy Bass
        float bass = std::sin(w) * 0.85f + std::sin(w * 2.0f) * 0.42f + std::sin(w * 3.0f) * 0.22f + std::sin(w * 4.0f) * 0.10f;
        waveTables_[3][i] = bass * 0.70f;

        // 4: Strings / Saw
        float saw = 0.0f;
        for (int h = 1; h <= 10; ++h) saw += ((h & 1) ? 1.0f : -1.0f) * (1.0f / h) * std::sin(w * h);
        waveTables_[4][i] = saw * 0.68f;

        // 5: Brass
        float brass = std::sin(w) + 0.65f * std::sin(w * 2.0f) + 0.55f * std::sin(w * 3.0f) +
                      0.38f * std::sin(w * 4.0f) + 0.24f * std::sin(w * 5.0f) + 0.14f * std::sin(w * 6.0f);
        waveTables_[5][i] = brass * 0.45f;

        // 6: Lead Synth (35% pulse)
        float sq = 0.0f;
        for (int h = 1; h <= 9; ++h) sq += (std::sin(h * 0.35f * kTwoPi * 0.5f) / h) * std::sin(w * h);
        waveTables_[6][i] = sq * 0.95f;

        // 7: Organ / Woodwind
        float org = std::sin(w) * 0.75f + std::sin(w * 2.0f) * 0.50f + std::sin(w * 3.0f) * 0.35f + std::sin(w * 4.0f) * 0.20f;
        waveTables_[7][i] = org * 0.62f;
    }
}

MidiSynth::PatchDef MidiSynth::getPatchForProgram(uint8_t program) const {
    uint8_t family = program >> 3;
    switch (family) {
        case 0: // Piano (0..7)
            return {0, 0.004f, 0.35f, 0.25f, 0.18f, 1.0015f, 0.55f, 0.0f, 1.0f};
        case 1: // Chromatic Percussion / Bells (8..15)
            return {1, 0.002f, 0.28f, 0.08f, 0.25f, 1.0020f, 0.85f, 0.0f, 0.95f};
        case 2: // Organ (16..23)
            return {7, 0.008f, 0.10f, 0.85f, 0.10f, 1.0030f, 0.65f, 0.002f, 0.85f};
        case 3: // Guitar (24..31)
            return {2, 0.004f, 0.30f, 0.45f, 0.16f, 1.0035f, 0.70f, 0.003f, 0.92f};
        case 4: // Bass (32..39)
            return {3, 0.003f, 0.22f, 0.55f, 0.12f, 1.0000f, 0.38f, 0.0f, 1.20f};
        case 5: // Strings (40..47)
        case 6: // Ensemble / Choir (48..55)
            return {4, 0.045f, 0.20f, 0.80f, 0.28f, 1.0055f, 0.48f, 0.004f, 0.78f};
        case 7: // Brass (56..63)
            return {5, 0.015f, 0.18f, 0.75f, 0.14f, 1.0040f, 0.68f, 0.003f, 0.90f};
        case 8: // Reed (64..71)
        case 9: // Pipe / Flute (72..79)
            return {7, 0.018f, 0.15f, 0.75f, 0.15f, 1.0020f, 0.52f, 0.005f, 0.88f};
        case 10: // Synth Lead (80..87)
            return {6, 0.005f, 0.20f, 0.72f, 0.14f, 1.0045f, 0.80f, 0.004f, 0.88f};
        case 11: // Synth Pad (88..95)
            return {4, 0.070f, 0.25f, 0.75f, 0.35f, 1.0070f, 0.40f, 0.005f, 0.72f};
        default: // Synth FX / Ethnic / Misc
            return {1, 0.006f, 0.25f, 0.35f, 0.20f, 1.0030f, 0.75f, 0.003f, 0.85f};
    }
}

inline float MidiSynth::sampleTable(uint8_t bank, float phase) const {
    float idxF = phase * static_cast<float>(kTableSize);
    int i0 = static_cast<int>(idxF) & (kTableSize - 1);
    int i1 = (i0 + 1) & (kTableSize - 1);
    float frac = idxF - std::floor(idxF);
    const float* tbl = waveTables_[bank & 7];
    return tbl[i0] + (tbl[i1] - tbl[i0]) * frac;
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
        channelExpr_[i] = 1.0f;
        channelPan_[i] = 0.5f;
        channelPitchBend_[i] = 1.0f;
        channelMod_[i] = 0.0f;
    }
    std::memset(delayL_, 0, sizeof(delayL_));
    std::memset(delayR_, 0, sizeof(delayR_));
    delayPos_ = 0;
    allNotesOff();
}

void MidiSynth::allNotesOff() {
    for (auto& v : voices_) {
        v.active = false;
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
    int slot = -1;
    float minEnv = 999.0f;
    for (int i = 0; i < kMaxVoices; ++i) {
        if (!voices_[i].active) {
            slot = i;
            break;
        }
        float score = voices_[i].env + (voices_[i].stage == ENV_RELEASE ? -1.0f : 0.0f);
        if (score < minEnv) {
            minEnv = score;
            slot = i;
        }
    }
    if (slot < 0) slot = 0;

    Voice& v = voices_[slot];
    v.active = true;
    v.isDrum = (ch == 9);
    v.stage = v.isDrum ? ENV_DECAY : ENV_ATTACK;
    v.channel = ch;
    v.note = note;
    v.program = channelProgram_[ch];
    v.patch = getPatchForProgram(v.program);
    v.velocity = (vel / 127.0f) * channelVol_[ch] * channelExpr_[ch];
    v.freq = midiNoteToFreq(note);
    v.phase = 0.0f;
    v.phase2 = 0.0f;
    v.env = v.isDrum ? 1.0f : 0.0f;
    v.age = 0.0f;
    v.lpState = 0.0f;
    v.rng = 0x9E3779B9u ^ (note * 2654435761u) ^ (slot * 97u);
}

void MidiSynth::noteOff(uint8_t ch, uint8_t note) {
    for (auto& v : voices_) {
        if (v.active && !v.isDrum && v.channel == ch && v.note == note) {
            v.stage = ENV_RELEASE;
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
        case 0xB0u:
            if (ev.data1 == 1) channelMod_[ch] = ev.data2 / 127.0f;
            else if (ev.data1 == 7) channelVol_[ch] = ev.data2 / 127.0f;
            else if (ev.data1 == 10) channelPan_[ch] = ev.data2 / 127.0f;
            else if (ev.data1 == 11) channelExpr_[ch] = ev.data2 / 127.0f;
            else if (ev.data1 == 120 || ev.data1 == 123) {
                for (auto& v : voices_) {
                    if (v.channel == ch) v.stage = ENV_RELEASE;
                }
            }
            break;
        case 0xC0u:
            channelProgram_[ch] = ev.data1;
            break;
        case 0xE0u: {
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
                if (v.note == 35 || v.note == 36) {
                    // Punchy Kick
                    float kFreq = 46.0f + 155.0f * std::exp(-v.age * 42.0f);
                    v.phase += kFreq * invSr;
                    if (v.phase >= 1.0f) v.phase -= 1.0f;
                    sample = std::sin(v.phase * kTwoPi) * 1.45f;
                    v.env *= 0.99935f;
                } else if (v.note == 38 || v.note == 40) {
                    // Crisp Snare
                    v.phase += (185.0f + 60.0f * std::exp(-v.age * 30.0f)) * invSr;
                    if (v.phase >= 1.0f) v.phase -= 1.0f;
                    float body = std::sin(v.phase * kTwoPi) * 0.55f;
                    float snap = fastNoise(v.rng) * 0.85f;
                    sample = body + snap;
                    v.env *= 0.99910f;
                } else if (v.note == 42 || v.note == 44 || v.note == 46) {
                    // Hi-hat (closed/pedal/open)
                    float n = fastNoise(v.rng);
                    float hp = n - v.lpState;
                    v.lpState = n * 0.65f;
                    sample = hp * 0.55f;
                    v.env *= (v.note == 46) ? 0.99962f : 0.99835f;
                } else if (v.note == 49 || v.note == 51 || v.note == 57) {
                    // Crash / Ride cymbal
                    float n = fastNoise(v.rng);
                    float hp = n - v.lpState;
                    v.lpState = n * 0.5f;
                    sample = hp * 0.50f;
                    v.env *= 0.99972f;
                } else {
                    // Toms / Claps / Percussion
                    float base = 85.0f + (v.note % 16) * 22.0f;
                    float tFreq = base + 75.0f * std::exp(-v.age * 24.0f);
                    v.phase += tFreq * invSr;
                    if (v.phase >= 1.0f) v.phase -= 1.0f;
                    sample = std::sin(v.phase * kTwoPi) * 0.72f + fastNoise(v.rng) * 0.25f;
                    v.env *= 0.99925f;
                }
                if (v.env < 0.002f) v.active = false;
            } else {
                // ADSR envelope
                if (v.stage == ENV_ATTACK) {
                    v.env += invSr / std::max(0.001f, v.patch.attackSec);
                    if (v.env >= 1.0f) {
                        v.env = 1.0f;
                        v.stage = ENV_DECAY;
                    }
                } else if (v.stage == ENV_DECAY) {
                    v.env -= (1.0f - v.patch.sustainLvl) * (invSr / std::max(0.01f, v.patch.decaySec));
                    if (v.env <= v.patch.sustainLvl) {
                        v.env = v.patch.sustainLvl;
                        v.stage = ENV_SUSTAIN;
                    }
                } else if (v.stage == ENV_SUSTAIN) {
                    // Gentle natural tail so stuck notes never hang forever
                    v.env *= 0.999985f;
                    if (v.env < 0.002f) v.active = false;
                } else {
                    v.env -= invSr / std::max(0.01f, v.patch.releaseSec);
                    if (v.env <= 0.001f) {
                        v.env = 0.0f;
                        v.active = false;
                    }
                }

                float vibDepth = v.patch.vibratoDepth + channelMod_[v.channel] * 0.012f;
                float vib = (vibDepth > 0.0f) ? (1.0f + vibDepth * std::sin(v.age * 34.5f)) : 1.0f;
                float freq = v.freq * channelPitchBend_[v.channel] * vib;

                v.phase += freq * invSr;
                if (v.phase >= 1.0f) v.phase -= 1.0f;

                float s = sampleTable(v.patch.waveBank, v.phase);
                if (v.patch.detuneRatio > 1.0005f) {
                    v.phase2 += (freq * v.patch.detuneRatio) * invSr;
                    if (v.phase2 >= 1.0f) v.phase2 -= 1.0f;
                    s = (s + sampleTable(v.patch.waveBank, v.phase2)) * 0.58f;
                }

                // Dynamic one-pole low-pass filter (brighter on attack, warmer on decay)
                float cutoff = std::clamp(v.patch.filterCutoff * (0.45f + 0.55f * v.env), 0.05f, 0.98f);
                v.lpState += cutoff * (s - v.lpState);
                sample = v.lpState * v.patch.gain;
            }

            float gain = v.velocity * v.env * 0.17f;
            float pan = channelPan_[v.channel];
            mixL += sample * gain * (1.0f - pan * 0.45f);
            mixR += sample * gain * (0.55f + pan * 0.45f);
        }

        // Subtle cross-channel stereo ambience
        float ambL = delayR_[delayPos_] * 0.16f;
        float ambR = delayL_[delayPos_] * 0.16f;
        delayL_[delayPos_] = mixL + ambL * 0.35f;
        delayR_[delayPos_] = mixR + ambR * 0.35f;
        delayPos_ = (delayPos_ + 1) & (kDelayLen - 1);

        float outL = std::tanh((mixL + ambL) * masterVol_);
        float outR = std::tanh((mixR + ambR) * masterVol_);

        stereoOut[f * 2 + 0] = static_cast<int16_t>(std::clamp(outL, -1.0f, 1.0f) * 30000.0f);
        stereoOut[f * 2 + 1] = static_cast<int16_t>(std::clamp(outR, -1.0f, 1.0f) * 30000.0f);
    }
}

} // namespace audio
