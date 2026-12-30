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

using Handle = int32_t; // 0 = null, >0 = heap object ID

enum class SlotKind : uint8_t {
    Int = 0,
    Long = 1,
    LongHigh = 2,
    Ref = 3
};

struct Slot {
    SlotKind kind = SlotKind::Int;
    int64_t val = 0; // int32_t for Int, int64_t for Long, Handle for Ref

    static Slot makeInt(int32_t v) { return Slot{SlotKind::Int, static_cast<int64_t>(v)}; }
    static Slot makeLong(int64_t v) { return Slot{SlotKind::Long, v}; }
    static Slot makeLongHigh() { return Slot{SlotKind::LongHigh, 0}; }
    static Slot makeRef(Handle h) { return Slot{SlotKind::Ref, static_cast<int64_t>(h)}; }

    int32_t asInt() const { return static_cast<int32_t>(val); }
    int64_t asLong() const { return val; }
    Handle asRef() const { return static_cast<Handle>(val); }
};

enum class ObjectKind : uint8_t {
    Instance = 0,
    ByteArray,    // byte[] and boolean[]
    CharArray,    // char[] (uint16_t)
    ShortArray,   // short[] (int16_t)
    IntArray,     // int[] (int32_t)
    LongArray,    // long[] (int64_t)
    RefArray,     // Object[] / multi-dim arrays
    StringObj     // java/lang/String
};

struct NativePayload {
    virtual ~NativePayload() = default;
    virtual void markRefs(const std::function<void(Handle)>& /*marker*/) {}
};

struct HeapObject {
    Handle id = 0;
    ObjectKind kind = ObjectKind::Instance;
    ClassInfo* cls = nullptr;
    std::string arrayTypeName; // e.g. "[B", "[[I", "[Lb;"
    bool marked = false;

    // Instance fields
    std::vector<Slot> fields;

    // Array payloads
    std::vector<int8_t> byteArr;
    std::vector<uint16_t> charArr;
    std::vector<int16_t> shortArr;
    std::vector<int32_t> intArr;
    std::vector<int64_t> longArr;
    std::vector<Handle> refArr;

    // String payload (UTF-16 code units matching Java charAt/length)
    std::u16string strVal;

    // Native C++ attachment (for Image, Graphics, Player, Hashtable, InputStream, etc.)
    std::shared_ptr<NativePayload> native;
};

struct CallFrame {
    ClassInfo* cls = nullptr;
    MethodInfo* method = nullptr;
    std::vector<Slot> locals;
    std::vector<Slot> stack;
    int32_t sp = 0;
    uint32_t pc = 0;

    void push(const Slot& s) {
        if (sp >= static_cast<int32_t>(stack.size())) stack.resize(sp + 8);
        stack[sp++] = s;
    }
    void pushInt(int32_t v) { push(Slot::makeInt(v)); }
    void pushRef(Handle h) { push(Slot::makeRef(h)); }
    void pushLong(int64_t v) {
        push(Slot::makeLong(v));
        push(Slot::makeLongHigh());
    }
    Slot pop() {
        if (sp <= 0) return Slot::makeInt(0);
        return stack[--sp];
    }
    int32_t popInt() { return pop().asInt(); }
    Handle popRef() { return pop().asRef(); }
    int64_t popLong() {
        (void)pop(); // LongHigh
        return pop().asLong();
    }
};

class Jvm;

// Native method handler: args[0] is 'this' for non-static methods.
// For wide (long) arguments, args still includes the LongHigh slot matching JVM calling convention.
// Return value (if any) is placed in retVal (and set hasRet=true, isWideRet=true for long).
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

    // Class loading & initialization
    ClassInfo* loadClass(const std::string& name);
    ClassInfo* registerNativeClass(const std::string& name, const std::string& superName = "java/lang/Object");
    void ensureInitialized(ClassInfo* cls);

    // Native method registration: key = "cls.name:desc"
    void registerNative(const std::string& cls, const std::string& name, const std::string& desc, NativeMethodFn fn);

    // Heap allocation & access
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

    HeapObject* getObject(Handle h);
    std::string getStringUtf8(Handle h);
    std::u16string getStringUtf16(Handle h);

    // Pinning handles across GC
    void pinHandle(Handle h);
    void unpinHandle(Handle h);
    void collectGarbage();
    size_t heapObjectCount() const { return heap_.size(); }

    // Static fields
    std::vector<Slot>& getStaticFields(ClassInfo* cls);
    bool findStaticField(ClassInfo* cls, const std::string& name, const std::string& desc, ClassInfo*& ownerCls, int32_t& slot);
    int32_t findInstanceField(ClassInfo* cls, const std::string& name, const std::string& desc);

    // Type checking
    bool isSubclassOf(ClassInfo* sub, const std::string& targetName);
    bool isInstanceOf(Handle h, const std::string& targetName);

    // Execution
    NativeCallResult invokeMethod(ClassInfo* cls, MethodInfo* method, const std::vector<Slot>& args);
    NativeCallResult invokeVirtualByName(Handle target, const std::string& name, const std::string& desc, const std::vector<Slot>& extraArgs = {});
    NativeCallResult invokeStaticByName(const std::string& clsName, const std::string& name, const std::string& desc, const std::vector<Slot>& args = {});

    // Exceptions
    void throwException(const std::string& excClass, const std::string& message = "");
    bool hasPendingException() const { return pendingException_ != 0; }
    Handle takePendingException() { Handle h = pendingException_; pendingException_ = 0; return h; }

    // Execution abort / stop flag
    void requestStop() { stopRequested_ = true; }
    bool isStopRequested() const { return stopRequested_; }

    // GC guard for native methods holding temporary handles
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

    // Constant pool interned string cache: (ClassInfo*, cpIdx) -> Handle
    std::unordered_map<uint64_t, Handle> cpStrings_;

    // Heap
    std::unordered_map<Handle, std::unique_ptr<HeapObject>> heap_;
    Handle nextHandle_ = 1;
    size_t gcThreshold_ = 16384;
    std::vector<Handle> pinnedHandles_;
    std::vector<Handle> tempRoots_;

    // Active frames stack (stored via pointers for GC root scanning across re-entrant calls)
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
};

} // namespace jvm
