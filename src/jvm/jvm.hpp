#pragma once

#include "class_file.hpp"
#include "jar_loader.hpp"

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace jvm {

using Handle = int32_t; // 0 = null, >0 = direct index into heapSlots_

enum class SlotKind : uint8_t {
    Int = 0,
    Long = 1,
    LongHigh = 2,
    Ref = 3
};

struct Slot {
    SlotKind kind = SlotKind::Int;
    int64_t val = 0;

    static inline Slot makeInt(int32_t v) { return Slot{SlotKind::Int, static_cast<int64_t>(v)}; }
    static inline Slot makeLong(int64_t v) { return Slot{SlotKind::Long, v}; }
    static inline Slot makeLongHigh() { return Slot{SlotKind::LongHigh, 0}; }
    static inline Slot makeRef(Handle h) { return Slot{SlotKind::Ref, static_cast<int64_t>(h)}; }

    inline int32_t asInt() const { return static_cast<int32_t>(val); }
    inline int64_t asLong() const { return val; }
    inline Handle asRef() const { return static_cast<Handle>(val); }
};

enum class ObjectKind : uint8_t {
    Instance = 0,
    ByteArray,
    CharArray,
    ShortArray,
    IntArray,
    LongArray,
    RefArray,
    StringObj
};

struct NativePayload {
    virtual ~NativePayload() = default;
    virtual void markRefs(const std::function<void(Handle)>& /*marker*/) {}
};

struct HeapObject {
    Handle id = 0;
    ObjectKind kind = ObjectKind::Instance;
    ClassInfo* cls = nullptr;
    std::string arrayTypeName;
    bool marked = false;

    std::vector<Slot> fields;
    std::vector<int8_t> byteArr;
    std::vector<uint16_t> charArr;
    std::vector<int16_t> shortArr;
    std::vector<int32_t> intArr;
    std::vector<int64_t> longArr;
    std::vector<Handle> refArr;
    std::u16string strVal;
    std::shared_ptr<NativePayload> native;
};

struct CallFrame {
    static constexpr int kInlineSlots = 32;

    ClassInfo* cls = nullptr;
    MethodInfo* method = nullptr;
    Slot* locals = nullptr;
    Slot* stack = nullptr;
    int32_t localCount = 0;
    int32_t stackCap = 0;
    int32_t sp = 0;
    uint32_t pc = 0;

    Slot inlineLocals[kInlineSlots];
    Slot inlineStack[kInlineSlots];
    std::vector<Slot> heapLocals;
    std::vector<Slot> heapStack;

    void init(ClassInfo* c, MethodInfo* m, int minLocals) {
        cls = c;
        method = m;
        sp = 0;
        pc = 0;
        localCount = (m->maxLocals > minLocals ? m->maxLocals : minLocals) + 2;
        stackCap = m->maxStack + 8;

        if (localCount <= kInlineSlots) {
            locals = inlineLocals;
            for (int i = 0; i < localCount; ++i) locals[i] = Slot::makeInt(0);
        } else {
            heapLocals.assign(static_cast<size_t>(localCount), Slot::makeInt(0));
            locals = heapLocals.data();
        }

        if (stackCap <= kInlineSlots) {
            stack = inlineStack;
        } else {
            heapStack.resize(static_cast<size_t>(stackCap));
            stack = heapStack.data();
        }
    }

    inline void push(const Slot& s) {
        if (__builtin_expect(sp >= stackCap, 0)) {
            int newCap = stackCap * 2 + 8;
            if (stack == inlineStack) {
                heapStack.resize(static_cast<size_t>(newCap));
                for (int i = 0; i < sp; ++i) heapStack[i] = inlineStack[i];
            } else {
                heapStack.resize(static_cast<size_t>(newCap));
            }
            stack = heapStack.data();
            stackCap = newCap;
        }
        stack[sp++] = s;
    }
    inline void pushInt(int32_t v) { push(Slot::makeInt(v)); }
    inline void pushRef(Handle h) { push(Slot::makeRef(h)); }
    inline void pushLong(int64_t v) {
        push(Slot::makeLong(v));
        push(Slot::makeLongHigh());
    }
    inline Slot pop() {
        return (__builtin_expect(sp > 0, 1)) ? stack[--sp] : Slot::makeInt(0);
    }
    inline int32_t popInt() { return pop().asInt(); }
    inline Handle popRef() { return pop().asRef(); }
    inline int64_t popLong() {
        (void)pop();
        return pop().asLong();
    }
};

class Jvm;

struct NativeCallResult {
    bool hasRet = false;
    bool isWide = false;
    Slot ret{};
};

using NativeMethodFn = std::function<NativeCallResult(Jvm&, const std::vector<Slot>& args)>;

class Jvm {
public:
    explicit Jvm(JarLoader& jar);
    ~Jvm();

    JarLoader& jar() { return jar_; }

    ClassInfo* loadClass(const std::string& name);
    ClassInfo* registerNativeClass(const std::string& name, const std::string& superName = "java/lang/Object");
    void ensureInitialized(ClassInfo* cls);

    void registerNative(const std::string& cls, const std::string& name, const std::string& desc, NativeMethodFn fn);

    Handle allocObject(ClassInfo* cls);
    Handle allocObjectByName(const std::string& clsName);
    Handle allocStringUtf8(const std::string& utf8);
    Handle allocStringUtf16(const std::u16string& u16);
    Handle allocByteArray(int32_t len, bool isBoolean = false);
    Handle allocCharArray(int32_t len);
    Handle allocShortArray(int32_t len);
    Handle allocIntArray(int32_t len);
    Handle allocLongArray(int32_t len);
    Handle allocRefArray(const std::string& elemClassOrDesc, int32_t len);
    Handle allocMultiArray(const std::string& desc, const std::vector<int32_t>& dims, size_t dimIdx);

    // O(1) direct flat-table object lookup
    inline HeapObject* getObject(Handle h) {
        if (__builtin_expect(h <= 0 || static_cast<size_t>(h) >= heapSlots_.size(), 0)) return nullptr;
        return heapSlots_[static_cast<size_t>(h)].get();
    }

    std::string getStringUtf8(Handle h);
    std::u16string getStringUtf16(Handle h);

    void pinHandle(Handle h);
    void unpinHandle(Handle h);
    void collectGarbage();
    size_t heapObjectCount() const { return liveObjectCount_; }

    std::vector<Slot>& getStaticFields(ClassInfo* cls);
    bool findStaticField(ClassInfo* cls, const std::string& name, const std::string& desc, ClassInfo*& ownerCls, int32_t& slot);
    int32_t findInstanceField(ClassInfo* cls, const std::string& name, const std::string& desc);

    bool isSubclassOf(ClassInfo* sub, const std::string& targetName);
    bool isInstanceOf(Handle h, const std::string& targetName);

    NativeCallResult invokeMethod(ClassInfo* cls, MethodInfo* method, const Slot* args, int argCount);
    NativeCallResult invokeMethod(ClassInfo* cls, MethodInfo* method, const std::vector<Slot>& args);
    NativeCallResult invokeVirtualByName(Handle target, const std::string& name, const std::string& desc, const std::vector<Slot>& extraArgs = {});
    NativeCallResult invokeStaticByName(const std::string& clsName, const std::string& name, const std::string& desc, const std::vector<Slot>& args = {});

    void throwException(const std::string& excClass, const std::string& message = "");
    inline bool hasPendingException() const { return pendingException_ != 0; }
    Handle takePendingException() { Handle h = pendingException_; pendingException_ = 0; return h; }

    void requestStop() { stopRequested_ = true; }
    bool isStopRequested() const { return stopRequested_; }

    struct TempRootGuard {
        Jvm& vm;
        size_t savedSize;
        explicit TempRootGuard(Jvm& v) : vm(v), savedSize(v.tempRoots_.size()) {}
        void add(Handle h) { if (h != 0) vm.tempRoots_.push_back(h); }
        ~TempRootGuard() { vm.tempRoots_.resize(savedSize); }
    };

private:
    JarLoader& jar_;
    std::unordered_map<std::string, std::unique_ptr<ClassInfo>> classes_;
    std::unordered_map<ClassInfo*, std::vector<Slot>> staticFields_;
    std::unordered_map<std::string, NativeMethodFn> natives_;

    // O(1) direct-indexed heap table + free list
    std::vector<std::unique_ptr<HeapObject>> heapSlots_;
    std::vector<Handle> freeHandles_;
    size_t liveObjectCount_ = 0;
    size_t gcThreshold_ = 16384;
    std::vector<Handle> pinnedHandles_;
    std::vector<Handle> tempRoots_;

    // Cached string constants rooted for GC
    std::vector<Handle> cpStringRoots_;

    std::vector<CallFrame*> activeFrames_;

    Handle pendingException_ = 0;
    bool stopRequested_ = false;
    bool gcInProgress_ = false;

    void layoutFields(ClassInfo* cls);
    Handle allocRawObject(ObjectKind kind, ClassInfo* cls);
    void maybeGc();
    void markHandle(Handle h);
    MethodInfo* resolveMethod(ClassInfo* startCls, const std::string& name, const std::string& desc, ClassInfo*& definingCls);
    NativeMethodFn* findNative(ClassInfo* cls, const std::string& fallbackClsName, const std::string& name, const std::string& desc);
    bool dispatchInvoke(uint8_t op, CallFrame& frame, uint16_t cpIdx);
    bool handleExceptionInFrame(CallFrame& frame, uint32_t throwPc);
    Handle getCpString(ClassInfo* cls, uint16_t cpIdx);
    ResolvedCpEntry& resolveStaticFieldCp(ClassInfo* cls, uint16_t cpIdx);
    ResolvedCpEntry& resolveInstFieldCp(ClassInfo* cls, uint16_t cpIdx);
    ClassInfo* resolveClassCp(ClassInfo* cls, uint16_t cpIdx);
};

} // namespace jvm
