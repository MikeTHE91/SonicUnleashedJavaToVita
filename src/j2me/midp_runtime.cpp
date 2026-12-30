#include "midp_runtime.hpp"
#include "../platform/platform.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <unordered_map>

namespace j2me {

namespace {

using jvm::Handle;
using jvm::HeapObject;
using jvm::Jvm;
using jvm::NativeCallResult;
using jvm::NativePayload;
using jvm::ObjectKind;
using jvm::Slot;

NativeCallResult retVoid() { return NativeCallResult{false, false, Slot::makeInt(0)}; }
NativeCallResult retInt(int32_t v) { return NativeCallResult{true, false, Slot::makeInt(v)}; }
NativeCallResult retLong(int64_t v) { return NativeCallResult{true, true, Slot::makeLong(v)}; }
NativeCallResult retRef(Handle h) { return NativeCallResult{true, false, Slot::makeRef(h)}; }

// Payloads for native Java objects
struct IntegerPayload : NativePayload {
    int32_t value = 0;
    explicit IntegerPayload(int32_t v) : value(v) {}
};

struct StringBufferPayload : NativePayload {
    std::u16string buf;
};

struct InputStreamPayload : NativePayload {
    std::vector<uint8_t> data;
    size_t pos = 0;
    bool closed = false;
};

struct RandomPayload : NativePayload {
    uint64_t seed = 0;
    void setSeed(int64_t s) {
        seed = (static_cast<uint64_t>(s) ^ 0x5DEECE66DULL) & ((1ULL << 48) - 1);
    }
    int32_t next(int bits) {
        seed = (seed * 0x5DEECE66DULL + 0xBULL) & ((1ULL << 48) - 1);
        return static_cast<int32_t>(seed >> (48 - bits));
    }
    int32_t nextInt() { return next(32); }
};

struct ThreadPayload : NativePayload {
    Handle runnable = 0;
    void markRefs(const std::function<void(Handle)>& marker) override {
        if (runnable != 0) marker(runnable);
    }
};

struct HashtablePayload : NativePayload {
    struct Entry {
        Handle key;
        Handle val;
    };
    std::vector<Entry> entries;

    void markRefs(const std::function<void(Handle)>& marker) override {
        for (const auto& e : entries) {
            marker(e.key);
            marker(e.val);
        }
    }
};

bool javaKeyEquals(Jvm& vm, Handle a, Handle b) {
    if (a == b) return true;
    HeapObject* oa = vm.getObject(a);
    HeapObject* ob = vm.getObject(b);
    if (!oa || !ob) return false;
    if (oa->kind == ObjectKind::StringObj && ob->kind == ObjectKind::StringObj) {
        return oa->strVal == ob->strVal;
    }
    auto ia = std::dynamic_pointer_cast<IntegerPayload>(oa->native);
    auto ib = std::dynamic_pointer_cast<IntegerPayload>(ob->native);
    if (ia && ib) return ia->value == ib->value;
    return false;
}

struct PlayerPayload : NativePayload {
    static constexpr int kClosed = 0;
    static constexpr int kUnrealized = 100;
    static constexpr int kRealized = 200;
    static constexpr int kPrefetched = 300;
    static constexpr int kStarted = 400;

    std::shared_ptr<audio::MidiTrackData> track;
    int state = kUnrealized;
    int loopCount = 1;
    int volume = 100;
    uint64_t token = 0;
};

struct VolumeControlPayload : NativePayload {
    Handle playerHandle = 0;
    void markRefs(const std::function<void(Handle)>& marker) override {
        if (playerHandle != 0) marker(playerHandle);
    }
};

struct RecordStorePayload : NativePayload {
    std::string name;
    std::string filePath;
    std::vector<std::vector<uint8_t>> records; // 0-indexed internally, 1-indexed in API
    bool open = true;

    bool saveToDisk() const {
        if (filePath.empty()) return false;
        FILE* f = std::fopen(filePath.c_str(), "wb");
        if (!f) return false;
        uint32_t count = static_cast<uint32_t>(records.size());
        std::fwrite(&count, sizeof(count), 1, f);
        for (const auto& rec : records) {
            uint32_t sz = static_cast<uint32_t>(rec.size());
            std::fwrite(&sz, sizeof(sz), 1, f);
            if (sz > 0) std::fwrite(rec.data(), 1, sz, f);
        }
        std::fclose(f);
        return true;
    }

    bool loadFromDisk() {
        FILE* f = std::fopen(filePath.c_str(), "rb");
        if (!f) return false;
        uint32_t count = 0;
        if (std::fread(&count, sizeof(count), 1, f) != 1 || count > 4096) {
            std::fclose(f);
            return false;
        }
        records.resize(count);
        for (uint32_t i = 0; i < count; ++i) {
            uint32_t sz = 0;
            if (std::fread(&sz, sizeof(sz), 1, f) != 1 || sz > 1024 * 1024) {
                std::fclose(f);
                return false;
            }
            records[i].resize(sz);
            if (sz > 0 && std::fread(records[i].data(), 1, sz, f) != sz) {
                std::fclose(f);
                return false;
            }
        }
        std::fclose(f);
        return true;
    }
};

std::string sanitizeFilename(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (char c : s) {
        if (std::isalnum(static_cast<unsigned char>(c)) || c == '_' || c == '-') out.push_back(c);
        else out.push_back('_');
    }
    return out.empty() ? "default" : out;
}

std::u16string decodeBytesToUtf16(const int8_t* bytes, int32_t off, int32_t len, const std::string& enc) {
    std::u16string out;
    if (len <= 0) return out;
    const uint8_t* u = reinterpret_cast<const uint8_t*>(bytes + off);
    if (enc == "UTF-8" || enc == "utf-8" || enc == "UTF8" || enc.empty()) {
        int32_t i = 0;
        while (i < len) {
            uint8_t b0 = u[i];
            if (b0 < 0x80) {
                out.push_back(static_cast<char16_t>(b0));
                i += 1;
            } else if ((b0 & 0xE0) == 0xC0 && i + 1 < len) {
                out.push_back(static_cast<char16_t>(((b0 & 0x1F) << 6) | (u[i + 1] & 0x3F)));
                i += 2;
            } else if ((b0 & 0xF0) == 0xE0 && i + 2 < len) {
                out.push_back(static_cast<char16_t>(((b0 & 0x0F) << 12) | ((u[i + 1] & 0x3F) << 6) | (u[i + 2] & 0x3F)));
                i += 3;
            } else {
                out.push_back(static_cast<char16_t>(b0));
                i += 1;
            }
        }
    } else {
        for (int32_t i = 0; i < len; ++i) {
            out.push_back(static_cast<char16_t>(u[i]));
        }
    }
    return out;
}

} // namespace

MidpRuntime::MidpRuntime(Jvm& vm) : vm_(vm) {
    // Register MIDP / MMAPI / RMS class hierarchy
    vm_.registerNativeClass("javax/microedition/midlet/MIDlet", "java/lang/Object");
    vm_.registerNativeClass("javax/microedition/lcdui/Displayable", "java/lang/Object");
    vm_.registerNativeClass("javax/microedition/lcdui/Canvas", "javax/microedition/lcdui/Displayable");
    vm_.registerNativeClass("javax/microedition/lcdui/Display", "java/lang/Object");
    vm_.registerNativeClass("javax/microedition/lcdui/Graphics", "java/lang/Object");
    vm_.registerNativeClass("javax/microedition/lcdui/Image", "java/lang/Object");
    vm_.registerNativeClass("javax/microedition/media/Manager", "java/lang/Object");
    vm_.registerNativeClass("javax/microedition/media/Controllable", "java/lang/Object");
    vm_.registerNativeClass("javax/microedition/media/Player", "javax/microedition/media/Controllable");
    vm_.registerNativeClass("javax/microedition/media/Control", "java/lang/Object");
    vm_.registerNativeClass("javax/microedition/media/control/VolumeControl", "javax/microedition/media/Control");
    vm_.registerNativeClass("javax/microedition/rms/RecordStore", "java/lang/Object");
    vm_.registerNativeClass("javax/microedition/rms/RecordStoreException", "java/lang/Exception");
    vm_.registerNativeClass("javax/microedition/rms/RecordStoreNotFoundException", "javax/microedition/rms/RecordStoreException");
}

MidpRuntime::~MidpRuntime() {
    synth_.stop();
}

void MidpRuntime::registerAllNatives() {
    runtimeSingleton_ = vm_.allocObjectByName("java/lang/Runtime");
    vm_.pinHandle(runtimeSingleton_);

    systemOut_ = vm_.allocObjectByName("java/io/PrintStream");
    vm_.pinHandle(systemOut_);

    displaySingleton_ = vm_.allocObjectByName("javax/microedition/lcdui/Display");
    vm_.pinHandle(displaySingleton_);

    mainThreadHandle_ = vm_.allocObjectByName("java/lang/Thread");
    vm_.pinHandle(mainThreadHandle_);

    // Allocate primary 176x220 framebuffer Image + Graphics
    screenImageHandle_ = vm_.allocObjectByName("javax/microedition/lcdui/Image");
    vm_.pinHandle(screenImageHandle_);
    auto screenImg = std::make_shared<ImagePayload>(kScreenWidth, kScreenHeight, false, 0xFF000000u);
    vm_.getObject(screenImageHandle_)->native = screenImg;

    screenGraphicsHandle_ = vm_.allocObjectByName("javax/microedition/lcdui/Graphics");
    vm_.pinHandle(screenGraphicsHandle_);
    auto screenGfx = std::make_shared<GraphicsPayload>();
    screenGfx->targetImageHandle = screenImageHandle_;
    screenGfx->target = screenImg.get();
    screenGfx->resetClip();
    vm_.getObject(screenGraphicsHandle_)->native = screenGfx;

    registerJavaLang();
    registerJavaIo();
    registerJavaUtil();
    registerMidletAndLcdui();
    registerMedia();
    registerRms();
}

void MidpRuntime::registerJavaLang() {
    // Object
    vm_.registerNative("java/lang/Object", "<init>", "()V", [](Jvm&, const std::vector<Slot>&) {
        return retVoid();
    });
    vm_.registerNative("java/lang/Object", "getClass", "()Ljava/lang/Class;", [](Jvm& vm, const std::vector<Slot>&) {
        return retRef(vm.allocObjectByName("java/lang/Class"));
    });
    vm_.registerNative("java/lang/Object", "equals", "(Ljava/lang/Object;)Z", [](Jvm& vm, const std::vector<Slot>& args) {
        return retInt(javaKeyEquals(vm, args[0].asRef(), args[1].asRef()) ? 1 : 0);
    });

    // Class.getResourceAsStream
    vm_.registerNative("java/lang/Class", "getResourceAsStream", "(Ljava/lang/String;)Ljava/io/InputStream;",
                       [](Jvm& vm, const std::vector<Slot>& args) {
        std::string path = vm.getStringUtf8(args[1].asRef());
        const auto* entry = vm.jar().getEntry(path);
        if (!entry) {
            return retRef(0);
        }
        Handle h = vm.allocObjectByName("java/io/ByteArrayInputStream");
        auto p = std::make_shared<InputStreamPayload>();
        p->data = *entry;
        p->pos = 0;
        vm.getObject(h)->native = p;
        return retRef(h);
    });

    // System
    vm_.registerNative("java/lang/System", "$get_out", "Ljava/io/PrintStream;", [this](Jvm&, const std::vector<Slot>&) {
        return retRef(systemOut_);
    });
    vm_.registerNative("java/lang/System", "currentTimeMillis", "()J", [](Jvm&, const std::vector<Slot>&) {
        return retLong(platform::currentTimeMillis());
    });
    vm_.registerNative("java/lang/System", "gc", "()V", [](Jvm& vm, const std::vector<Slot>&) {
        vm.collectGarbage();
        return retVoid();
    });
    vm_.registerNative("java/lang/System", "arraycopy", "(Ljava/lang/Object;ILjava/lang/Object;II)V",
                       [](Jvm& vm, const std::vector<Slot>& args) {
        HeapObject* src = vm.getObject(args[0].asRef());
        int32_t srcPos = args[1].asInt();
        HeapObject* dst = vm.getObject(args[2].asRef());
        int32_t dstPos = args[3].asInt();
        int32_t len = args[4].asInt();
        if (!src || !dst || len <= 0) return retVoid();
        if (srcPos < 0 || dstPos < 0) return retVoid();

        switch (src->kind) {
            case ObjectKind::ByteArray: {
                int32_t n = std::min<int32_t>(len, std::min<int32_t>(
                    static_cast<int32_t>(src->byteArr.size()) - srcPos,
                    static_cast<int32_t>(dst->byteArr.size()) - dstPos));
                if (n > 0) std::memmove(&dst->byteArr[dstPos], &src->byteArr[srcPos], n * sizeof(int8_t));
                break;
            }
            case ObjectKind::CharArray: {
                int32_t n = std::min<int32_t>(len, std::min<int32_t>(
                    static_cast<int32_t>(src->charArr.size()) - srcPos,
                    static_cast<int32_t>(dst->charArr.size()) - dstPos));
                if (n > 0) std::memmove(&dst->charArr[dstPos], &src->charArr[srcPos], n * sizeof(uint16_t));
                break;
            }
            case ObjectKind::ShortArray: {
                int32_t n = std::min<int32_t>(len, std::min<int32_t>(
                    static_cast<int32_t>(src->shortArr.size()) - srcPos,
                    static_cast<int32_t>(dst->shortArr.size()) - dstPos));
                if (n > 0) std::memmove(&dst->shortArr[dstPos], &src->shortArr[srcPos], n * sizeof(int16_t));
                break;
            }
            case ObjectKind::IntArray: {
                int32_t n = std::min<int32_t>(len, std::min<int32_t>(
                    static_cast<int32_t>(src->intArr.size()) - srcPos,
                    static_cast<int32_t>(dst->intArr.size()) - dstPos));
                if (n > 0) std::memmove(&dst->intArr[dstPos], &src->intArr[srcPos], n * sizeof(int32_t));
                break;
            }
            case ObjectKind::LongArray: {
                int32_t n = std::min<int32_t>(len, std::min<int32_t>(
                    static_cast<int32_t>(src->longArr.size()) - srcPos,
                    static_cast<int32_t>(dst->longArr.size()) - dstPos));
                if (n > 0) std::memmove(&dst->longArr[dstPos], &src->longArr[srcPos], n * sizeof(int64_t));
                break;
            }
            case ObjectKind::RefArray: {
                int32_t n = std::min<int32_t>(len, std::min<int32_t>(
                    static_cast<int32_t>(src->refArr.size()) - srcPos,
                    static_cast<int32_t>(dst->refArr.size()) - dstPos));
                if (n > 0) std::memmove(&dst->refArr[dstPos], &src->refArr[srcPos], n * sizeof(Handle));
                break;
            }
            default:
                break;
        }
        return retVoid();
    });

    // Runtime
    vm_.registerNative("java/lang/Runtime", "getRuntime", "()Ljava/lang/Runtime;", [this](Jvm&, const std::vector<Slot>&) {
        return retRef(runtimeSingleton_);
    });
    vm_.registerNative("java/lang/Runtime", "totalMemory", "()J", [](Jvm&, const std::vector<Slot>&) {
        return retLong(16 * 1024 * 1024);
    });
    vm_.registerNative("java/lang/Runtime", "freeMemory", "()J", [](Jvm&, const std::vector<Slot>&) {
        return retLong(12 * 1024 * 1024);
    });

    // Math
    vm_.registerNative("java/lang/Math", "abs", "(I)I", [](Jvm&, const std::vector<Slot>& args) {
        int32_t v = args[0].asInt();
        return retInt(v < 0 ? -v : v);
    });
    vm_.registerNative("java/lang/Math", "max", "(II)I", [](Jvm&, const std::vector<Slot>& args) {
        return retInt(std::max(args[0].asInt(), args[1].asInt()));
    });
    vm_.registerNative("java/lang/Math", "min", "(II)I", [](Jvm&, const std::vector<Slot>& args) {
        return retInt(std::min(args[0].asInt(), args[1].asInt()));
    });
    vm_.registerNative("java/lang/Math", "max", "(JJ)J", [](Jvm&, const std::vector<Slot>& args) {
        return retLong(std::max(args[0].asLong(), args[2].asLong()));
    });
    vm_.registerNative("java/lang/Math", "min", "(JJ)J", [](Jvm&, const std::vector<Slot>& args) {
        return retLong(std::min(args[0].asLong(), args[2].asLong()));
    });

    // Integer
    vm_.registerNative("java/lang/Integer", "<init>", "(I)V", [](Jvm& vm, const std::vector<Slot>& args) {
        HeapObject* o = vm.getObject(args[0].asRef());
        if (o) o->native = std::make_shared<IntegerPayload>(args[1].asInt());
        return retVoid();
    });
    vm_.registerNative("java/lang/Integer", "byteValue", "()B", [](Jvm& vm, const std::vector<Slot>& args) {
        HeapObject* o = vm.getObject(args[0].asRef());
        auto p = o ? std::dynamic_pointer_cast<IntegerPayload>(o->native) : nullptr;
        return retInt(p ? static_cast<int32_t>(static_cast<int8_t>(p->value)) : 0);
    });
    vm_.registerNative("java/lang/Integer", "parseInt", "(Ljava/lang/String;)I", [](Jvm& vm, const std::vector<Slot>& args) {
        std::string s = vm.getStringUtf8(args[0].asRef());
        try {
            return retInt(static_cast<int32_t>(std::stol(s)));
        } catch (...) {
            vm.throwException("java/lang/NumberFormatException");
            return retInt(0);
        }
    });
    vm_.registerNative("java/lang/Integer", "toString", "(I)Ljava/lang/String;", [](Jvm& vm, const std::vector<Slot>& args) {
        return retRef(vm.allocStringUtf8(std::to_string(args[0].asInt())));
    });
    vm_.registerNative("java/lang/Integer", "toHexString", "(I)Ljava/lang/String;", [](Jvm& vm, const std::vector<Slot>& args) {
        char buf[16];
        std::snprintf(buf, sizeof(buf), "%x", static_cast<uint32_t>(args[0].asInt()));
        return retRef(vm.allocStringUtf8(buf));
    });

    // String
    vm_.registerNative("java/lang/String", "<init>", "([BIILjava/lang/String;)V", [](Jvm& vm, const std::vector<Slot>& args) {
        HeapObject* self = vm.getObject(args[0].asRef());
        HeapObject* arr = vm.getObject(args[1].asRef());
        int32_t off = args[2].asInt();
        int32_t len = args[3].asInt();
        std::string enc = vm.getStringUtf8(args[4].asRef());
        if (self && arr && arr->kind == ObjectKind::ByteArray) {
            self->kind = ObjectKind::StringObj;
            if (off < 0) off = 0;
            if (off + len > static_cast<int32_t>(arr->byteArr.size())) {
                len = static_cast<int32_t>(arr->byteArr.size()) - off;
            }
            self->strVal = decodeBytesToUtf16(arr->byteArr.data(), off, len, enc);
        }
        return retVoid();
    });
    vm_.registerNative("java/lang/String", "<init>", "([BLjava/lang/String;)V", [](Jvm& vm, const std::vector<Slot>& args) {
        HeapObject* self = vm.getObject(args[0].asRef());
        HeapObject* arr = vm.getObject(args[1].asRef());
        std::string enc = vm.getStringUtf8(args[2].asRef());
        if (self && arr && arr->kind == ObjectKind::ByteArray) {
            self->kind = ObjectKind::StringObj;
            self->strVal = decodeBytesToUtf16(arr->byteArr.data(), 0, static_cast<int32_t>(arr->byteArr.size()), enc);
        }
        return retVoid();
    });
    vm_.registerNative("java/lang/String", "length", "()I", [](Jvm& vm, const std::vector<Slot>& args) {
        HeapObject* s = vm.getObject(args[0].asRef());
        return retInt(s ? static_cast<int32_t>(s->strVal.size()) : 0);
    });
    vm_.registerNative("java/lang/String", "charAt", "(I)C", [](Jvm& vm, const std::vector<Slot>& args) {
        HeapObject* s = vm.getObject(args[0].asRef());
        int32_t idx = args[1].asInt();
        if (!s || idx < 0 || static_cast<size_t>(idx) >= s->strVal.size()) return retInt(0);
        return retInt(static_cast<int32_t>(s->strVal[idx]));
    });
    vm_.registerNative("java/lang/String", "equals", "(Ljava/lang/Object;)Z", [](Jvm& vm, const std::vector<Slot>& args) {
        return retInt(javaKeyEquals(vm, args[0].asRef(), args[1].asRef()) ? 1 : 0);
    });
    vm_.registerNative("java/lang/String", "compareTo", "(Ljava/lang/String;)I", [](Jvm& vm, const std::vector<Slot>& args) {
        std::u16string a = vm.getStringUtf16(args[0].asRef());
        std::u16string b = vm.getStringUtf16(args[1].asRef());
        int cmp = a.compare(b);
        return retInt(cmp < 0 ? -1 : (cmp > 0 ? 1 : 0));
    });
    vm_.registerNative("java/lang/String", "indexOf", "(I)I", [](Jvm& vm, const std::vector<Slot>& args) {
        std::u16string s = vm.getStringUtf16(args[0].asRef());
        char16_t ch = static_cast<char16_t>(args[1].asInt());
        size_t p = s.find(ch);
        return retInt(p == std::u16string::npos ? -1 : static_cast<int32_t>(p));
    });
    vm_.registerNative("java/lang/String", "indexOf", "(II)I", [](Jvm& vm, const std::vector<Slot>& args) {
        std::u16string s = vm.getStringUtf16(args[0].asRef());
        char16_t ch = static_cast<char16_t>(args[1].asInt());
        int32_t from = std::max<int32_t>(0, args[2].asInt());
        size_t p = (static_cast<size_t>(from) < s.size()) ? s.find(ch, static_cast<size_t>(from)) : std::u16string::npos;
        return retInt(p == std::u16string::npos ? -1 : static_cast<int32_t>(p));
    });
    vm_.registerNative("java/lang/String", "indexOf", "(Ljava/lang/String;)I", [](Jvm& vm, const std::vector<Slot>& args) {
        std::u16string s = vm.getStringUtf16(args[0].asRef());
        std::u16string sub = vm.getStringUtf16(args[1].asRef());
        size_t p = s.find(sub);
        return retInt(p == std::u16string::npos ? -1 : static_cast<int32_t>(p));
    });
    vm_.registerNative("java/lang/String", "substring", "(I)Ljava/lang/String;", [](Jvm& vm, const std::vector<Slot>& args) {
        std::u16string s = vm.getStringUtf16(args[0].asRef());
        int32_t begin = std::clamp<int32_t>(args[1].asInt(), 0, static_cast<int32_t>(s.size()));
        return retRef(vm.allocStringUtf16(s.substr(static_cast<size_t>(begin))));
    });
    vm_.registerNative("java/lang/String", "substring", "(II)Ljava/lang/String;", [](Jvm& vm, const std::vector<Slot>& args) {
        std::u16string s = vm.getStringUtf16(args[0].asRef());
        int32_t begin = std::clamp<int32_t>(args[1].asInt(), 0, static_cast<int32_t>(s.size()));
        int32_t end = std::clamp<int32_t>(args[2].asInt(), begin, static_cast<int32_t>(s.size()));
        return retRef(vm.allocStringUtf16(s.substr(static_cast<size_t>(begin), static_cast<size_t>(end - begin))));
    });
    vm_.registerNative("java/lang/String", "toUpperCase", "()Ljava/lang/String;", [](Jvm& vm, const std::vector<Slot>& args) {
        std::u16string s = vm.getStringUtf16(args[0].asRef());
        for (char16_t& c : s) {
            if (c >= 'a' && c <= 'z') c = static_cast<char16_t>(c - 'a' + 'A');
        }
        return retRef(vm.allocStringUtf16(s));
    });

    // StringBuffer
    vm_.registerNative("java/lang/StringBuffer", "<init>", "()V", [](Jvm& vm, const std::vector<Slot>& args) {
        HeapObject* o = vm.getObject(args[0].asRef());
        if (o) o->native = std::make_shared<StringBufferPayload>();
        return retVoid();
    });
    vm_.registerNative("java/lang/StringBuffer", "append", "(C)Ljava/lang/StringBuffer;", [](Jvm& vm, const std::vector<Slot>& args) {
        HeapObject* o = vm.getObject(args[0].asRef());
        if (o) {
            auto p = std::dynamic_pointer_cast<StringBufferPayload>(o->native);
            if (!p) { p = std::make_shared<StringBufferPayload>(); o->native = p; }
            p->buf.push_back(static_cast<char16_t>(args[1].asInt()));
        }
        return retRef(args[0].asRef());
    });
    vm_.registerNative("java/lang/StringBuffer", "append", "(I)Ljava/lang/StringBuffer;", [](Jvm& vm, const std::vector<Slot>& args) {
        HeapObject* o = vm.getObject(args[0].asRef());
        if (o) {
            auto p = std::dynamic_pointer_cast<StringBufferPayload>(o->native);
            if (!p) { p = std::make_shared<StringBufferPayload>(); o->native = p; }
            std::string s = std::to_string(args[1].asInt());
            for (char c : s) p->buf.push_back(static_cast<char16_t>(c));
        }
        return retRef(args[0].asRef());
    });
    vm_.registerNative("java/lang/StringBuffer", "append", "(J)Ljava/lang/StringBuffer;", [](Jvm& vm, const std::vector<Slot>& args) {
        HeapObject* o = vm.getObject(args[0].asRef());
        if (o) {
            auto p = std::dynamic_pointer_cast<StringBufferPayload>(o->native);
            if (!p) { p = std::make_shared<StringBufferPayload>(); o->native = p; }
            std::string s = std::to_string(args[1].asLong());
            for (char c : s) p->buf.push_back(static_cast<char16_t>(c));
        }
        return retRef(args[0].asRef());
    });
    vm_.registerNative("java/lang/StringBuffer", "append", "(Ljava/lang/String;)Ljava/lang/StringBuffer;", [](Jvm& vm, const std::vector<Slot>& args) {
        HeapObject* o = vm.getObject(args[0].asRef());
        if (o) {
            auto p = std::dynamic_pointer_cast<StringBufferPayload>(o->native);
            if (!p) { p = std::make_shared<StringBufferPayload>(); o->native = p; }
            if (args[1].asRef() == 0) {
                p->buf += u"null";
            } else {
                p->buf += vm.getStringUtf16(args[1].asRef());
            }
        }
        return retRef(args[0].asRef());
    });
    vm_.registerNative("java/lang/StringBuffer", "toString", "()Ljava/lang/String;", [](Jvm& vm, const std::vector<Slot>& args) {
        HeapObject* o = vm.getObject(args[0].asRef());
        auto p = o ? std::dynamic_pointer_cast<StringBufferPayload>(o->native) : nullptr;
        return retRef(vm.allocStringUtf16(p ? p->buf : u""));
    });

    // Thread
    vm_.registerNative("java/lang/Thread", "<init>", "(Ljava/lang/Runnable;)V", [](Jvm& vm, const std::vector<Slot>& args) {
        HeapObject* o = vm.getObject(args[0].asRef());
        if (o) {
            auto tp = std::make_shared<ThreadPayload>();
            tp->runnable = args[1].asRef();
            o->native = tp;
        }
        return retVoid();
    });
    vm_.registerNative("java/lang/Thread", "currentThread", "()Ljava/lang/Thread;", [this](Jvm&, const std::vector<Slot>&) {
        return retRef(mainThreadHandle_);
    });
    vm_.registerNative("java/lang/Thread", "start", "()V", [this](Jvm& vm, const std::vector<Slot>& args) {
        HeapObject* o = vm.getObject(args[0].asRef());
        auto tp = o ? std::dynamic_pointer_cast<ThreadPayload>(o->native) : nullptr;
        if (tp && tp->runnable != 0) {
            vm.pinHandle(tp->runnable);
            startedRunnables_.push_back(tp->runnable);
        }
        return retVoid();
    });
    vm_.registerNative("java/lang/Thread", "sleep", "(J)V", [this](Jvm& vm, const std::vector<Slot>& args) {
        int64_t ms = args[0].asLong();
        if (ms > 0) platform::sleepMillis(ms);
        if (!platform::isRunning()) {
            vm.requestStop();
        }
        return retVoid();
    });

    // Throwable
    vm_.registerNative("java/lang/Throwable", "printStackTrace", "()V", [](Jvm&, const std::vector<Slot>&) {
        platform::logError("Java Throwable.printStackTrace()");
        return retVoid();
    });
}

void MidpRuntime::registerJavaIo() {
    vm_.registerNative("java/io/PrintStream", "println", "(Ljava/lang/String;)V", [](Jvm& vm, const std::vector<Slot>& args) {
        std::string s = vm.getStringUtf8(args[1].asRef());
        platform::logInfo("[J2ME] %s", s.c_str());
        return retVoid();
    });

    vm_.registerNative("java/io/ByteArrayInputStream", "<init>", "([B)V", [](Jvm& vm, const std::vector<Slot>& args) {
        HeapObject* self = vm.getObject(args[0].asRef());
        HeapObject* arr = vm.getObject(args[1].asRef());
        if (self) {
            auto p = std::make_shared<InputStreamPayload>();
            if (arr && arr->kind == ObjectKind::ByteArray) {
                p->data.resize(arr->byteArr.size());
                if (!arr->byteArr.empty()) {
                    std::memcpy(p->data.data(), arr->byteArr.data(), arr->byteArr.size());
                }
            }
            self->native = p;
        }
        return retVoid();
    });

    auto readSingle = [](Jvm& vm, const std::vector<Slot>& args) {
        HeapObject* self = vm.getObject(args[0].asRef());
        auto p = self ? std::dynamic_pointer_cast<InputStreamPayload>(self->native) : nullptr;
        if (!p || p->closed || p->pos >= p->data.size()) return retInt(-1);
        return retInt(static_cast<int32_t>(p->data[p->pos++]));
    };
    auto readBuf = [](Jvm& vm, const std::vector<Slot>& args) {
        HeapObject* self = vm.getObject(args[0].asRef());
        HeapObject* arr = vm.getObject(args[1].asRef());
        int32_t off = args[2].asInt();
        int32_t len = args[3].asInt();
        auto p = self ? std::dynamic_pointer_cast<InputStreamPayload>(self->native) : nullptr;
        if (!p || p->closed || !arr || arr->kind != ObjectKind::ByteArray) return retInt(-1);
        if (len <= 0) return retInt(0);
        if (p->pos >= p->data.size()) return retInt(-1);
        size_t avail = p->data.size() - p->pos;
        size_t maxBuf = (off >= 0 && static_cast<size_t>(off) < arr->byteArr.size()) ? (arr->byteArr.size() - static_cast<size_t>(off)) : 0;
        size_t n = std::min<size_t>({static_cast<size_t>(len), avail, maxBuf});
        if (n > 0) {
            std::memcpy(&arr->byteArr[off], p->data.data() + p->pos, n);
            p->pos += n;
        }
        return retInt(static_cast<int32_t>(n));
    };
    auto closeStream = [](Jvm& vm, const std::vector<Slot>& args) {
        HeapObject* self = vm.getObject(args[0].asRef());
        auto p = self ? std::dynamic_pointer_cast<InputStreamPayload>(self->native) : nullptr;
        if (p) p->closed = true;
        return retVoid();
    };

    vm_.registerNative("java/io/InputStream", "read", "()I", readSingle);
    vm_.registerNative("java/io/InputStream", "read", "([BII)I", readBuf);
    vm_.registerNative("java/io/InputStream", "close", "()V", closeStream);
    vm_.registerNative("java/io/ByteArrayInputStream", "read", "()I", readSingle);
    vm_.registerNative("java/io/ByteArrayInputStream", "read", "([BII)I", readBuf);
    vm_.registerNative("java/io/ByteArrayInputStream", "close", "()V", closeStream);
}

void MidpRuntime::registerJavaUtil() {
    // Hashtable
    vm_.registerNative("java/util/Hashtable", "<init>", "()V", [](Jvm& vm, const std::vector<Slot>& args) {
        HeapObject* o = vm.getObject(args[0].asRef());
        if (o) o->native = std::make_shared<HashtablePayload>();
        return retVoid();
    });
    vm_.registerNative("java/util/Hashtable", "put", "(Ljava/lang/Object;Ljava/lang/Object;)Ljava/lang/Object;",
                       [](Jvm& vm, const std::vector<Slot>& args) {
        HeapObject* o = vm.getObject(args[0].asRef());
        Handle k = args[1].asRef();
        Handle v = args[2].asRef();
        if (!o) return retRef(0);
        auto p = std::dynamic_pointer_cast<HashtablePayload>(o->native);
        if (!p) { p = std::make_shared<HashtablePayload>(); o->native = p; }
        for (auto& e : p->entries) {
            if (javaKeyEquals(vm, e.key, k)) {
                Handle old = e.val;
                e.val = v;
                return retRef(old);
            }
        }
        p->entries.push_back({k, v});
        return retRef(0);
    });
    vm_.registerNative("java/util/Hashtable", "get", "(Ljava/lang/Object;)Ljava/lang/Object;",
                       [](Jvm& vm, const std::vector<Slot>& args) {
        HeapObject* o = vm.getObject(args[0].asRef());
        Handle k = args[1].asRef();
        auto p = o ? std::dynamic_pointer_cast<HashtablePayload>(o->native) : nullptr;
        if (!p) return retRef(0);
        for (const auto& e : p->entries) {
            if (javaKeyEquals(vm, e.key, k)) return retRef(e.val);
        }
        return retRef(0);
    });
    vm_.registerNative("java/util/Hashtable", "remove", "(Ljava/lang/Object;)Ljava/lang/Object;",
                       [](Jvm& vm, const std::vector<Slot>& args) {
        HeapObject* o = vm.getObject(args[0].asRef());
        Handle k = args[1].asRef();
        auto p = o ? std::dynamic_pointer_cast<HashtablePayload>(o->native) : nullptr;
        if (!p) return retRef(0);
        for (auto it = p->entries.begin(); it != p->entries.end(); ++it) {
            if (javaKeyEquals(vm, it->key, k)) {
                Handle old = it->val;
                p->entries.erase(it);
                return retRef(old);
            }
        }
        return retRef(0);
    });

    // Random
    vm_.registerNative("java/util/Random", "<init>", "(J)V", [](Jvm& vm, const std::vector<Slot>& args) {
        HeapObject* o = vm.getObject(args[0].asRef());
        if (o) {
            auto r = std::make_shared<RandomPayload>();
            r->setSeed(args[1].asLong());
            o->native = r;
        }
        return retVoid();
    });
    vm_.registerNative("java/util/Random", "setSeed", "(J)V", [](Jvm& vm, const std::vector<Slot>& args) {
        HeapObject* o = vm.getObject(args[0].asRef());
        if (o) {
            auto r = std::dynamic_pointer_cast<RandomPayload>(o->native);
            if (!r) { r = std::make_shared<RandomPayload>(); o->native = r; }
            r->setSeed(args[1].asLong());
        }
        return retVoid();
    });
    vm_.registerNative("java/util/Random", "nextInt", "()I", [](Jvm& vm, const std::vector<Slot>& args) {
        HeapObject* o = vm.getObject(args[0].asRef());
        auto r = o ? std::dynamic_pointer_cast<RandomPayload>(o->native) : nullptr;
        return retInt(r ? r->nextInt() : 0);
    });
}

void MidpRuntime::registerMidletAndLcdui() {
    // MIDlet
    vm_.registerNative("javax/microedition/midlet/MIDlet", "<init>", "()V", [](Jvm&, const std::vector<Slot>&) {
        return retVoid();
    });
    vm_.registerNative("javax/microedition/midlet/MIDlet", "getAppProperty", "(Ljava/lang/String;)Ljava/lang/String;",
                       [](Jvm& vm, const std::vector<Slot>& args) {
        std::string key = vm.getStringUtf8(args[1].asRef());
        std::string val = vm.jar().getManifestProperty(key);
        if (val.empty()) return retRef(0);
        return retRef(vm.allocStringUtf8(val));
    });
    vm_.registerNative("javax/microedition/midlet/MIDlet", "notifyDestroyed", "()V", [this](Jvm& vm, const std::vector<Slot>&) {
        platform::requestExit();
        vm.requestStop();
        return retVoid();
    });

    // Display
    vm_.registerNative("javax/microedition/lcdui/Display", "getDisplay", "(Ljavax/microedition/midlet/MIDlet;)Ljavax/microedition/lcdui/Display;",
                       [this](Jvm&, const std::vector<Slot>&) {
        return retRef(displaySingleton_);
    });
    vm_.registerNative("javax/microedition/lcdui/Display", "setCurrent", "(Ljavax/microedition/lcdui/Displayable;)V",
                       [this](Jvm& vm, const std::vector<Slot>& args) {
        if (currentDisplayable_ != 0) vm.unpinHandle(currentDisplayable_);
        currentDisplayable_ = args[1].asRef();
        if (currentDisplayable_ != 0) {
            vm.pinHandle(currentDisplayable_);
            vm.invokeVirtualByName(currentDisplayable_, "sizeChanged", "(II)V",
                                   {Slot::makeInt(kScreenWidth), Slot::makeInt(kScreenHeight)});
        }
        return retVoid();
    });
    vm_.registerNative("javax/microedition/lcdui/Display", "getCurrent", "()Ljavax/microedition/lcdui/Displayable;",
                       [this](Jvm&, const std::vector<Slot>&) {
        return retRef(currentDisplayable_);
    });

    // Canvas
    vm_.registerNative("javax/microedition/lcdui/Canvas", "<init>", "()V", [](Jvm&, const std::vector<Slot>&) {
        return retVoid();
    });
    vm_.registerNative("javax/microedition/lcdui/Canvas", "setFullScreenMode", "(Z)V", [](Jvm&, const std::vector<Slot>&) {
        return retVoid();
    });
    vm_.registerNative("javax/microedition/lcdui/Canvas", "repaint", "()V", [this](Jvm&, const std::vector<Slot>&) {
        repaintRequested_ = true;
        return retVoid();
    });
    vm_.registerNative("javax/microedition/lcdui/Canvas", "serviceRepaints", "()V", [this](Jvm&, const std::vector<Slot>&) {
        if (repaintRequested_) {
            repaintRequested_ = false;
            performRepaintAndPresent();
        }
        return retVoid();
    });

    // Image
    vm_.registerNative("javax/microedition/lcdui/Image", "createImage", "(II)Ljavax/microedition/lcdui/Image;",
                       [](Jvm& vm, const std::vector<Slot>& args) {
        int32_t w = std::max<int32_t>(1, args[0].asInt());
        int32_t h = std::max<int32_t>(1, args[1].asInt());
        Handle hImg = vm.allocObjectByName("javax/microedition/lcdui/Image");
        vm.getObject(hImg)->native = std::make_shared<ImagePayload>(w, h, false, 0xFFFFFFFFu);
        return retRef(hImg);
    });
    vm_.registerNative("javax/microedition/lcdui/Image", "createRGBImage", "([IIIZ)Ljavax/microedition/lcdui/Image;",
                       [](Jvm& vm, const std::vector<Slot>& args) {
        HeapObject* arr = vm.getObject(args[0].asRef());
        int32_t w = std::max<int32_t>(1, args[1].asInt());
        int32_t h = std::max<int32_t>(1, args[2].asInt());
        bool processAlpha = (args[3].asInt() != 0);
        Handle hImg = vm.allocObjectByName("javax/microedition/lcdui/Image");
        auto img = std::make_shared<ImagePayload>(w, h, processAlpha, 0x00000000u);
        if (arr && arr->kind == ObjectKind::IntArray) {
            size_t n = std::min(img->pixels.size(), arr->intArr.size());
            for (size_t i = 0; i < n; ++i) {
                uint32_t p = static_cast<uint32_t>(arr->intArr[i]);
                img->pixels[i] = processAlpha ? p : (p | 0xFF000000u);
            }
        }
        vm.getObject(hImg)->native = img;
        return retRef(hImg);
    });
    vm_.registerNative("javax/microedition/lcdui/Image", "getWidth", "()I", [](Jvm& vm, const std::vector<Slot>& args) {
        HeapObject* o = vm.getObject(args[0].asRef());
        auto img = o ? std::dynamic_pointer_cast<ImagePayload>(o->native) : nullptr;
        return retInt(img ? img->width : 0);
    });
    vm_.registerNative("javax/microedition/lcdui/Image", "getHeight", "()I", [](Jvm& vm, const std::vector<Slot>& args) {
        HeapObject* o = vm.getObject(args[0].asRef());
        auto img = o ? std::dynamic_pointer_cast<ImagePayload>(o->native) : nullptr;
        return retInt(img ? img->height : 0);
    });
    vm_.registerNative("javax/microedition/lcdui/Image", "getGraphics", "()Ljavax/microedition/lcdui/Graphics;",
                       [](Jvm& vm, const std::vector<Slot>& args) {
        Handle imgH = args[0].asRef();
        HeapObject* o = vm.getObject(imgH);
        auto img = o ? std::dynamic_pointer_cast<ImagePayload>(o->native) : nullptr;
        Jvm::TempRootGuard guard(vm);
        guard.add(imgH);
        Handle gfxH = vm.allocObjectByName("javax/microedition/lcdui/Graphics");
        auto gfx = std::make_shared<GraphicsPayload>();
        gfx->targetImageHandle = imgH;
        gfx->target = img.get();
        gfx->resetClip();
        vm.getObject(gfxH)->native = gfx;
        return retRef(gfxH);
    });

    // Graphics
    auto getGfx = [](Jvm& vm, Handle h) -> GraphicsPayload* {
        HeapObject* o = vm.getObject(h);
        if (!o) return nullptr;
        return dynamic_cast<GraphicsPayload*>(o->native.get());
    };
    auto getImg = [](Jvm& vm, Handle h) -> ImagePayload* {
        HeapObject* o = vm.getObject(h);
        if (!o) return nullptr;
        return dynamic_cast<ImagePayload*>(o->native.get());
    };

    vm_.registerNative("javax/microedition/lcdui/Graphics", "setColor", "(I)V", [getGfx](Jvm& vm, const std::vector<Slot>& args) {
        if (auto* g = getGfx(vm, args[0].asRef())) g->setColor(args[1].asInt());
        return retVoid();
    });
    vm_.registerNative("javax/microedition/lcdui/Graphics", "getColor", "()I", [getGfx](Jvm& vm, const std::vector<Slot>& args) {
        auto* g = getGfx(vm, args[0].asRef());
        return retInt(g ? g->getColor() : 0);
    });
    vm_.registerNative("javax/microedition/lcdui/Graphics", "setClip", "(IIII)V", [getGfx](Jvm& vm, const std::vector<Slot>& args) {
        if (auto* g = getGfx(vm, args[0].asRef())) {
            g->setClip(args[1].asInt(), args[2].asInt(), args[3].asInt(), args[4].asInt());
        }
        return retVoid();
    });
    vm_.registerNative("javax/microedition/lcdui/Graphics", "getClipX", "()I", [getGfx](Jvm& vm, const std::vector<Slot>& args) {
        auto* g = getGfx(vm, args[0].asRef());
        return retInt(g ? g->clipX : 0);
    });
    vm_.registerNative("javax/microedition/lcdui/Graphics", "getClipY", "()I", [getGfx](Jvm& vm, const std::vector<Slot>& args) {
        auto* g = getGfx(vm, args[0].asRef());
        return retInt(g ? g->clipY : 0);
    });
    vm_.registerNative("javax/microedition/lcdui/Graphics", "getClipWidth", "()I", [getGfx](Jvm& vm, const std::vector<Slot>& args) {
        auto* g = getGfx(vm, args[0].asRef());
        return retInt(g ? g->clipW : 0);
    });
    vm_.registerNative("javax/microedition/lcdui/Graphics", "getClipHeight", "()I", [getGfx](Jvm& vm, const std::vector<Slot>& args) {
        auto* g = getGfx(vm, args[0].asRef());
        return retInt(g ? g->clipH : 0);
    });
    vm_.registerNative("javax/microedition/lcdui/Graphics", "fillRect", "(IIII)V", [getGfx](Jvm& vm, const std::vector<Slot>& args) {
        if (auto* g = getGfx(vm, args[0].asRef())) {
            g->fillRect(args[1].asInt(), args[2].asInt(), args[3].asInt(), args[4].asInt());
        }
        return retVoid();
    });
    vm_.registerNative("javax/microedition/lcdui/Graphics", "drawRect", "(IIII)V", [getGfx](Jvm& vm, const std::vector<Slot>& args) {
        if (auto* g = getGfx(vm, args[0].asRef())) {
            g->drawRect(args[1].asInt(), args[2].asInt(), args[3].asInt(), args[4].asInt());
        }
        return retVoid();
    });
    vm_.registerNative("javax/microedition/lcdui/Graphics", "drawLine", "(IIII)V", [getGfx](Jvm& vm, const std::vector<Slot>& args) {
        if (auto* g = getGfx(vm, args[0].asRef())) {
            g->drawLine(args[1].asInt(), args[2].asInt(), args[3].asInt(), args[4].asInt());
        }
        return retVoid();
    });
    vm_.registerNative("javax/microedition/lcdui/Graphics", "drawArc", "(IIIIII)V", [getGfx](Jvm& vm, const std::vector<Slot>& args) {
        if (auto* g = getGfx(vm, args[0].asRef())) {
            g->drawArc(args[1].asInt(), args[2].asInt(), args[3].asInt(), args[4].asInt(), args[5].asInt(), args[6].asInt());
        }
        return retVoid();
    });
    vm_.registerNative("javax/microedition/lcdui/Graphics", "fillArc", "(IIIIII)V", [getGfx](Jvm& vm, const std::vector<Slot>& args) {
        if (auto* g = getGfx(vm, args[0].asRef())) {
            g->fillArc(args[1].asInt(), args[2].asInt(), args[3].asInt(), args[4].asInt(), args[5].asInt(), args[6].asInt());
        }
        return retVoid();
    });
    vm_.registerNative("javax/microedition/lcdui/Graphics", "fillTriangle", "(IIIIII)V", [getGfx](Jvm& vm, const std::vector<Slot>& args) {
        if (auto* g = getGfx(vm, args[0].asRef())) {
            g->fillTriangle(args[1].asInt(), args[2].asInt(), args[3].asInt(), args[4].asInt(), args[5].asInt(), args[6].asInt());
        }
        return retVoid();
    });
    vm_.registerNative("javax/microedition/lcdui/Graphics", "drawImage", "(Ljavax/microedition/lcdui/Image;III)V",
                       [getGfx, getImg](Jvm& vm, const std::vector<Slot>& args) {
        auto* g = getGfx(vm, args[0].asRef());
        auto* img = getImg(vm, args[1].asRef());
        if (g && img) g->drawImage(img, args[2].asInt(), args[3].asInt(), args[4].asInt());
        return retVoid();
    });
    vm_.registerNative("javax/microedition/lcdui/Graphics", "drawRegion", "(Ljavax/microedition/lcdui/Image;IIIIIIII)V",
                       [getGfx, getImg](Jvm& vm, const std::vector<Slot>& args) {
        auto* g = getGfx(vm, args[0].asRef());
        auto* img = getImg(vm, args[1].asRef());
        if (g && img) {
            g->drawRegion(img, args[2].asInt(), args[3].asInt(), args[4].asInt(), args[5].asInt(),
                          args[6].asInt(), args[7].asInt(), args[8].asInt(), args[9].asInt());
        }
        return retVoid();
    });
    vm_.registerNative("javax/microedition/lcdui/Graphics", "drawString", "(Ljava/lang/String;III)V",
                       [getGfx](Jvm& vm, const std::vector<Slot>& args) {
        auto* g = getGfx(vm, args[0].asRef());
        if (g) g->drawString(vm.getStringUtf16(args[1].asRef()), args[2].asInt(), args[3].asInt(), args[4].asInt());
        return retVoid();
    });
}

void MidpRuntime::registerMedia() {
    vm_.registerNative("javax/microedition/media/Manager", "createPlayer",
                       "(Ljava/io/InputStream;Ljava/lang/String;)Ljavax/microedition/media/Player;",
                       [this](Jvm& vm, const std::vector<Slot>& args) {
        HeapObject* isObj = vm.getObject(args[0].asRef());
        auto is = isObj ? std::dynamic_pointer_cast<InputStreamPayload>(isObj->native) : nullptr;
        Handle ph = vm.allocObjectByName("javax/microedition/media/Player");
        auto pl = std::make_shared<PlayerPayload>();
        pl->token = nextPlayerToken_++;
        if (is && is->pos < is->data.size()) {
            pl->track = audio::MidiSynth::parseSmf(is->data.data() + is->pos, is->data.size() - is->pos);
            is->pos = is->data.size();
        }
        pl->state = PlayerPayload::kUnrealized;
        vm.getObject(ph)->native = pl;
        return retRef(ph);
    });

    auto getPl = [](Jvm& vm, Handle h) -> std::shared_ptr<PlayerPayload> {
        HeapObject* o = vm.getObject(h);
        return o ? std::dynamic_pointer_cast<PlayerPayload>(o->native) : nullptr;
    };

    vm_.registerNative("javax/microedition/media/Player", "realize", "()V", [getPl](Jvm& vm, const std::vector<Slot>& args) {
        if (auto p = getPl(vm, args[0].asRef())) {
            if (p->state < PlayerPayload::kRealized) p->state = PlayerPayload::kRealized;
        }
        return retVoid();
    });
    vm_.registerNative("javax/microedition/media/Player", "prefetch", "()V", [getPl](Jvm& vm, const std::vector<Slot>& args) {
        if (auto p = getPl(vm, args[0].asRef())) {
            if (p->state < PlayerPayload::kPrefetched) p->state = PlayerPayload::kPrefetched;
        }
        return retVoid();
    });
    vm_.registerNative("javax/microedition/media/Player", "setLoopCount", "(I)V", [getPl](Jvm& vm, const std::vector<Slot>& args) {
        if (auto p = getPl(vm, args[0].asRef())) {
            p->loopCount = args[1].asInt();
        }
        return retVoid();
    });
    vm_.registerNative("javax/microedition/media/Player", "start", "()V", [this, getPl](Jvm& vm, const std::vector<Slot>& args) {
        if (auto p = getPl(vm, args[0].asRef())) {
            p->state = PlayerPayload::kStarted;
            activePlayerToken_ = p->token;
            if (p->track) {
                synth_.play(p->track, p->loopCount, p->volume);
            }
        }
        return retVoid();
    });
    vm_.registerNative("javax/microedition/media/Player", "stop", "()V", [this, getPl](Jvm& vm, const std::vector<Slot>& args) {
        if (auto p = getPl(vm, args[0].asRef())) {
            if (activePlayerToken_ == p->token) {
                synth_.stop();
                activePlayerToken_ = 0;
            }
            if (p->state == PlayerPayload::kStarted) p->state = PlayerPayload::kPrefetched;
        }
        return retVoid();
    });
    vm_.registerNative("javax/microedition/media/Player", "deallocate", "()V", [this, getPl](Jvm& vm, const std::vector<Slot>& args) {
        if (auto p = getPl(vm, args[0].asRef())) {
            if (activePlayerToken_ == p->token) {
                synth_.stop();
                activePlayerToken_ = 0;
            }
            if (p->state > PlayerPayload::kRealized) p->state = PlayerPayload::kRealized;
        }
        return retVoid();
    });
    vm_.registerNative("javax/microedition/media/Player", "close", "()V", [this, getPl](Jvm& vm, const std::vector<Slot>& args) {
        if (auto p = getPl(vm, args[0].asRef())) {
            if (activePlayerToken_ == p->token) {
                synth_.stop();
                activePlayerToken_ = 0;
            }
            p->state = PlayerPayload::kClosed;
        }
        return retVoid();
    });
    vm_.registerNative("javax/microedition/media/Player", "getState", "()I", [this, getPl](Jvm& vm, const std::vector<Slot>& args) {
        auto p = getPl(vm, args[0].asRef());
        if (!p) return retInt(PlayerPayload::kClosed);
        if (p->state == PlayerPayload::kStarted) {
            if (activePlayerToken_ != p->token || !synth_.isPlaying()) {
                p->state = PlayerPayload::kPrefetched;
            }
        }
        return retInt(p->state);
    });

    auto getControlFn = [](Jvm& vm, const std::vector<Slot>& args) {
        Handle plH = args[0].asRef();
        std::string ctrlType = vm.getStringUtf8(args[1].asRef());
        if (ctrlType.find("VolumeControl") != std::string::npos) {
            Jvm::TempRootGuard guard(vm);
            guard.add(plH);
            Handle ch = vm.allocObjectByName("javax/microedition/media/control/VolumeControl");
            auto vc = std::make_shared<VolumeControlPayload>();
            vc->playerHandle = plH;
            vm.getObject(ch)->native = vc;
            return retRef(ch);
        }
        return retRef(0);
    };
    vm_.registerNative("javax/microedition/media/Controllable", "getControl", "(Ljava/lang/String;)Ljavax/microedition/media/Control;", getControlFn);
    vm_.registerNative("javax/microedition/media/Player", "getControl", "(Ljava/lang/String;)Ljavax/microedition/media/Control;", getControlFn);

    vm_.registerNative("javax/microedition/media/control/VolumeControl", "setLevel", "(I)I", [this, getPl](Jvm& vm, const std::vector<Slot>& args) {
        HeapObject* o = vm.getObject(args[0].asRef());
        auto vc = o ? std::dynamic_pointer_cast<VolumeControlPayload>(o->native) : nullptr;
        int32_t lvl = std::clamp<int32_t>(args[1].asInt(), 0, 100);
        if (vc) {
            if (auto p = getPl(vm, vc->playerHandle)) {
                p->volume = lvl;
                if (activePlayerToken_ == p->token) {
                    synth_.setVolume(lvl);
                }
            }
        }
        return retInt(lvl);
    });
}

void MidpRuntime::registerRms() {
    vm_.registerNative("javax/microedition/rms/RecordStore", "openRecordStore",
                       "(Ljava/lang/String;Z)Ljavax/microedition/rms/RecordStore;",
                       [](Jvm& vm, const std::vector<Slot>& args) {
        std::string name = vm.getStringUtf8(args[0].asRef());
        bool createIfNecessary = (args[1].asInt() != 0);
        std::string path = platform::getSaveDir() + "/rms_" + sanitizeFilename(name) + ".dat";

        auto rs = std::make_shared<RecordStorePayload>();
        rs->name = name;
        rs->filePath = path;

        bool loaded = rs->loadFromDisk();
        if (!loaded) {
            if (!createIfNecessary) {
                vm.throwException("javax/microedition/rms/RecordStoreNotFoundException");
                return retRef(0);
            }
            rs->saveToDisk();
        }

        Handle h = vm.allocObjectByName("javax/microedition/rms/RecordStore");
        vm.getObject(h)->native = rs;
        return retRef(h);
    });

    auto getRs = [](Jvm& vm, Handle h) -> std::shared_ptr<RecordStorePayload> {
        HeapObject* o = vm.getObject(h);
        return o ? std::dynamic_pointer_cast<RecordStorePayload>(o->native) : nullptr;
    };

    vm_.registerNative("javax/microedition/rms/RecordStore", "getNumRecords", "()I", [getRs](Jvm& vm, const std::vector<Slot>& args) {
        auto rs = getRs(vm, args[0].asRef());
        return retInt(rs ? static_cast<int32_t>(rs->records.size()) : 0);
    });

    vm_.registerNative("javax/microedition/rms/RecordStore", "addRecord", "([BII)I", [getRs](Jvm& vm, const std::vector<Slot>& args) {
        auto rs = getRs(vm, args[0].asRef());
        HeapObject* arr = vm.getObject(args[1].asRef());
        int32_t off = args[2].asInt();
        int32_t len = args[3].asInt();
        if (!rs) return retInt(0);
        std::vector<uint8_t> rec;
        if (arr && arr->kind == ObjectKind::ByteArray && len > 0 && off >= 0 &&
            static_cast<size_t>(off + len) <= arr->byteArr.size()) {
            rec.resize(static_cast<size_t>(len));
            std::memcpy(rec.data(), &arr->byteArr[off], static_cast<size_t>(len));
        }
        rs->records.push_back(std::move(rec));
        rs->saveToDisk();
        return retInt(static_cast<int32_t>(rs->records.size())); // 1-based recordId
    });

    vm_.registerNative("javax/microedition/rms/RecordStore", "setRecord", "(I[BII)V", [getRs](Jvm& vm, const std::vector<Slot>& args) {
        auto rs = getRs(vm, args[0].asRef());
        int32_t recId = args[1].asInt();
        HeapObject* arr = vm.getObject(args[2].asRef());
        int32_t off = args[3].asInt();
        int32_t len = args[4].asInt();
        if (!rs || recId < 1 || static_cast<size_t>(recId) > rs->records.size()) {
            vm.throwException("javax/microedition/rms/RecordStoreException");
            return retVoid();
        }
        std::vector<uint8_t> rec;
        if (arr && arr->kind == ObjectKind::ByteArray && len > 0 && off >= 0 &&
            static_cast<size_t>(off + len) <= arr->byteArr.size()) {
            rec.resize(static_cast<size_t>(len));
            std::memcpy(rec.data(), &arr->byteArr[off], static_cast<size_t>(len));
        }
        rs->records[static_cast<size_t>(recId - 1)] = std::move(rec);
        rs->saveToDisk();
        return retVoid();
    });

    vm_.registerNative("javax/microedition/rms/RecordStore", "getRecord", "(I[BI)I", [getRs](Jvm& vm, const std::vector<Slot>& args) {
        auto rs = getRs(vm, args[0].asRef());
        int32_t recId = args[1].asInt();
        HeapObject* arr = vm.getObject(args[2].asRef());
        int32_t off = args[3].asInt();
        if (!rs || recId < 1 || static_cast<size_t>(recId) > rs->records.size()) {
            vm.throwException("javax/microedition/rms/RecordStoreException");
            return retInt(0);
        }
        const auto& rec = rs->records[static_cast<size_t>(recId - 1)];
        if (arr && arr->kind == ObjectKind::ByteArray && off >= 0 &&
            static_cast<size_t>(off) + rec.size() <= arr->byteArr.size()) {
            if (!rec.empty()) {
                std::memcpy(&arr->byteArr[off], rec.data(), rec.size());
            }
            return retInt(static_cast<int32_t>(rec.size()));
        }
        vm.throwException("javax/microedition/rms/RecordStoreException");
        return retInt(0);
    });

    vm_.registerNative("javax/microedition/rms/RecordStore", "closeRecordStore", "()V", [getRs](Jvm& vm, const std::vector<Slot>& args) {
        if (auto rs = getRs(vm, args[0].asRef())) {
            rs->saveToDisk();
            rs->open = false;
        }
        return retVoid();
    });
}

void MidpRuntime::pumpInputEvents() {
    auto events = platform::pollInput();
    if (currentDisplayable_ == 0) return;
    for (const auto& ev : events) {
        if (ev.pressed) {
            vm_.invokeVirtualByName(currentDisplayable_, "keyPressed", "(I)V", {Slot::makeInt(ev.keyCode)});
        } else {
            vm_.invokeVirtualByName(currentDisplayable_, "keyReleased", "(I)V", {Slot::makeInt(ev.keyCode)});
        }
        if (vm_.hasPendingException()) {
            vm_.takePendingException();
        }
    }
}

void MidpRuntime::performRepaintAndPresent() {
    pumpInputEvents();
    if (!platform::isRunning()) {
        vm_.requestStop();
        return;
    }
    if (currentDisplayable_ == 0) return;

    HeapObject* gfxObj = vm_.getObject(screenGraphicsHandle_);
    auto* gfx = gfxObj ? dynamic_cast<GraphicsPayload*>(gfxObj->native.get()) : nullptr;
    if (gfx) {
        gfx->resetClip();
    }

    vm_.invokeVirtualByName(currentDisplayable_, "paint", "(Ljavax/microedition/lcdui/Graphics;)V",
                            {Slot::makeRef(screenGraphicsHandle_)});
    if (vm_.hasPendingException()) {
        platform::logError("Exception inside Canvas.paint()");
        vm_.takePendingException();
    }

    HeapObject* imgObj = vm_.getObject(screenImageHandle_);
    auto* img = imgObj ? dynamic_cast<ImagePayload*>(imgObj->native.get()) : nullptr;
    if (img) {
        platform::presentFrame(img->pixels.data(), img->width, img->height);
    }
}

bool MidpRuntime::startMidlet(const std::string& mainClassName) {
    platform::setAudioCallback([this](int16_t* out, int frames) {
        synth_.render(out, frames);
    });

    jvm::ClassInfo* midletCls = vm_.loadClass(mainClassName);
    if (!midletCls) {
        platform::logError("Failed to load MIDlet class: %s", mainClassName.c_str());
        return false;
    }

    midletInstance_ = vm_.allocObject(midletCls);
    vm_.pinHandle(midletInstance_);

    // Call <init>()V
    vm_.invokeVirtualByName(midletInstance_, "<init>", "()V");
    if (vm_.hasPendingException()) {
        platform::logError("Exception in MIDlet.<init>");
        vm_.takePendingException();
        return false;
    }

    // Call startApp()V
    vm_.invokeVirtualByName(midletInstance_, "startApp", "()V");
    if (vm_.hasPendingException()) {
        platform::logError("Exception in MIDlet.startApp");
        vm_.takePendingException();
        return false;
    }

    // Notify canvas showNotify if set
    if (currentDisplayable_ != 0) {
        vm_.invokeVirtualByName(currentDisplayable_, "showNotify", "()V");
        if (vm_.hasPendingException()) vm_.takePendingException();
    }

    // Run the started main game loop thread synchronously
    if (!startedRunnables_.empty()) {
        Handle mainRunnable = startedRunnables_.front();
        vm_.invokeVirtualByName(mainRunnable, "run", "()V");
        if (vm_.hasPendingException()) {
            platform::logError("Exception in main game thread run()");
            vm_.takePendingException();
        }
    }

    synth_.stop();
    return true;
}

} // namespace j2me
