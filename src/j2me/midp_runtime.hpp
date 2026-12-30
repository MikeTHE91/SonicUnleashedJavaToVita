#pragma once

#include "../audio/midi_synth.hpp"
#include "../jvm/jvm.hpp"
#include "graphics.hpp"

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace j2me {

class MidpRuntime {
public:
    static constexpr int kScreenWidth = 176;
    static constexpr int kScreenHeight = 220;

    explicit MidpRuntime(jvm::Jvm& vm);
    ~MidpRuntime();

    void registerAllNatives();
    bool startMidlet(const std::string& mainClassName = "GloftSOUN");

    audio::MidiSynth& synth() { return synth_; }

private:
    jvm::Jvm& vm_;
    audio::MidiSynth synth_;

    jvm::Handle runtimeSingleton_ = 0;
    jvm::Handle systemOut_ = 0;
    jvm::Handle displaySingleton_ = 0;
    jvm::Handle midletInstance_ = 0;
    jvm::Handle currentDisplayable_ = 0;
    jvm::Handle screenImageHandle_ = 0;
    jvm::Handle screenGraphicsHandle_ = 0;
    jvm::Handle mainThreadHandle_ = 0;
    std::vector<jvm::Handle> startedRunnables_;

    bool repaintRequested_ = false;
    uint64_t activePlayerToken_ = 0;
    uint64_t nextPlayerToken_ = 1;

    void registerJavaLang();
    void registerJavaIo();
    void registerJavaUtil();
    void registerMidletAndLcdui();
    void registerMedia();
    void registerRms();

    void performRepaintAndPresent();
    void pumpInputEvents();
};

} // namespace j2me
