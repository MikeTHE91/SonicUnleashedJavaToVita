#include "jvm.hpp"
#include "../platform/platform.hpp"

#include <algorithm>
#include <climits>
#include <cstring>

namespace jvm {

namespace {

inline int16_t readS16BE(const uint8_t* p) {
    return static_cast<int16_t>((p[0] << 8) | p[1]);
}

inline uint16_t readU16BE(const uint8_t* p) {
    return static_cast<uint16_t>((p[0] << 8) | p[1]);
}

inline int32_t readS32BE(const uint8_t* p) {
    return static_cast<int32_t>((static_cast<uint32_t>(p[0]) << 24) |
                                (static_cast<uint32_t>(p[1]) << 16) |
                                (static_cast<uint32_t>(p[2]) << 8) |
                                static_cast<uint32_t>(p[3]));
}

// Decode UTF-8 / Modified UTF-8 to UTF-16
std::u16string utf8ToUtf16(const std::string& s) {
    std::u16string out;
    out.reserve(s.size());
    size_t i = 0;
    while (i < s.size()) {
        uint8_t b0 = static_cast<uint8_t>(s[i]);
        if (b0 < 0x80) {
            out.push_back(static_cast<char16_t>(b0));
            i += 1;
        } else if ((b0 & 0xE0) == 0xC0 && i + 1 < s.size()) {
            uint8_t b1 = static_cast<uint8_t>(s[i + 1]);
            uint16_t ch = static_cast<uint16_t>(((b0 & 0x1F) << 6) | (b1 & 0x3F));
            out.push_back(static_cast<char16_t>(ch));
            i += 2;
        } else if ((b0 & 0xF0) == 0xE0 && i + 2 < s.size()) {
            uint8_t b1 = static_cast<uint8_t>(s[i + 1]);
            uint8_t b2 = static_cast<uint8_t>(s[i + 2]);
            uint16_t ch = static_cast<uint16_t>(((b0 & 0x0F) << 12) | ((b1 & 0x3F) << 6) | (b2 & 0x3F));
            out.push_back(static_cast<char16_t>(ch));
            i += 3;
        } else {
            out.push_back(static_cast<char16_t>(b0));
            i += 1;
        }
    }
    return out;
}

std::string utf16ToUtf8(const std::u16string& u) {
    std::string out;
    out.reserve(u.size());
    for (char16_t ch : u) {
        if (ch < 0x80) {
            out.push_back(static_cast<char>(ch));
        } else if (ch < 0x800) {
            out.push_back(static_cast<char>(0xC0 | (ch >> 6)));
            out.push_back(static_cast<char>(0x80 | (ch & 0x3F)));
        } else {
            out.push_back(static_cast<char>(0xE0 | (ch >> 12)));
            out.push_back(static_cast<char>(0x80 | ((ch >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (ch & 0x3F)));
        }
    }
    return out;
}

} // namespace

Jvm::Jvm(JarLoader& jar) : jar_(jar) {
    registerNativeClass("java/lang/Object", "");
    registerNativeClass("java/lang/Throwable", "java/lang/Object");
    registerNativeClass("java/lang/Exception", "java/lang/Throwable");
    registerNativeClass("java/lang/RuntimeException", "java/lang/Exception");
    registerNativeClass("java/lang/NullPointerException", "java/lang/RuntimeException");
    registerNativeClass("java/lang/ArithmeticException", "java/lang/RuntimeException");
    registerNativeClass("java/lang/ArrayIndexOutOfBoundsException", "java/lang/RuntimeException");
    registerNativeClass("java/lang/NumberFormatException", "java/lang/RuntimeException");
    registerNativeClass("java/lang/ClassCastException", "java/lang/RuntimeException");
    registerNativeClass("java/lang/String", "java/lang/Object");
    registerNativeClass("java/lang/StringBuffer", "java/lang/Object");
    registerNativeClass("java/lang/Class", "java/lang/Object");
    registerNativeClass("java/lang/Integer", "java/lang/Object");
    registerNativeClass("java/lang/Math", "java/lang/Object");
    registerNativeClass("java/lang/System", "java/lang/Object");
    registerNativeClass("java/lang/Runtime", "java/lang/Object");
    registerNativeClass("java/lang/Thread", "java/lang/Object");
    registerNativeClass("java/lang/Runnable", "java/lang/Object");
    registerNativeClass("java/io/InputStream", "java/lang/Object");
    registerNativeClass("java/io/ByteArrayInputStream", "java/io/InputStream");
    registerNativeClass("java/io/PrintStream", "java/lang/Object");
    registerNativeClass("java/util/Hashtable", "java/lang/Object");
    registerNativeClass("java/util/Random", "java/lang/Object");
}

Jvm::~Jvm() = default;

ClassInfo* Jvm::registerNativeClass(const std::string& name, const std::string& superName) {
    auto it = classes_.find(name);
    if (it != classes_.end()) return it->second.get();

    auto cls = std::make_unique<ClassInfo>();
    cls->name = name;
    cls->superName = superName;
    cls->isNativeStub = true;
    cls->initialized = true;
    ClassInfo* ptr = cls.get();
    classes_[name] = std::move(cls);

    if (!superName.empty()) {
        ptr->superClass = loadClass(superName);
        if (ptr->superClass) {
            ptr->instanceFieldCount = ptr->superClass->instanceFieldCount;
        }
    }
    return ptr;
}

ClassInfo* Jvm::loadClass(const std::string& name) {
    if (name.empty()) return nullptr;
    auto it = classes_.find(name);
    if (it != classes_.end()) return it->second.get();

    // Array classes or standard java/javax classes not in JAR
    std::string classPath = name + ".class";
    const auto* bytes = jar_.getEntry(classPath);
    if (!bytes) {
        // Create native stub class on demand
        return registerNativeClass(name, "java/lang/Object");
    }

    auto cls = std::make_unique<ClassInfo>();
    if (!parseClassFile(bytes->data(), bytes->size(), *cls)) {
        platform::logError("Failed to parse class %s", name.c_str());
        return nullptr;
    }

    ClassInfo* ptr = cls.get();
    classes_[name] = std::move(cls);

    if (!ptr->superName.empty()) {
        ptr->superClass = loadClass(ptr->superName);
    }
    layoutFields(ptr);
    return ptr;
}

void Jvm::layoutFields(ClassInfo* cls) {
    int32_t instSlot = cls->superClass ? cls->superClass->instanceFieldCount : 0;
    int32_t statSlot = 0;

    for (auto& f : cls->fields) {
        std::string key = f.name + ":" + f.descriptor;
        if (f.isStatic()) {
            f.slot = statSlot++;
            cls->staticFieldMap[key] = f.slot;
        } else {
            f.slot = instSlot++;
            cls->instanceFieldMap[key] = f.slot;
        }
    }
    cls->instanceFieldCount = instSlot;
    cls->staticFieldCount = statSlot;

    auto& sf = staticFields_[cls];
    sf.assign(statSlot, Slot::makeInt(0));
    for (const auto& f : cls->fields) {
        if (!f.isStatic()) continue;
        if (f.descriptor == "J") sf[f.slot] = Slot::makeLong(0);
        else if (!f.descriptor.empty() && (f.descriptor[0] == 'L' || f.descriptor[0] == '[')) {
            sf[f.slot] = Slot::makeRef(0);
        } else {
            sf[f.slot] = Slot::makeInt(0);
        }
    }
}

void Jvm::ensureInitialized(ClassInfo* cls) {
    if (!cls || cls->initialized) return;
    cls->initialized = true;

    if (cls->superClass) {
        ensureInitialized(cls->superClass);
    }

    auto it = cls->methodMap.find("<clinit>:()V");
    if (it != cls->methodMap.end()) {
        invokeMethod(cls, it->second, {});
        if (hasPendingException()) {
            platform::logError("Exception during <clinit> of %s", cls->name.c_str());
            takePendingException();
        }
    }
}

void Jvm::registerNative(const std::string& cls, const std::string& name, const std::string& desc, NativeMethodFn fn) {
    natives_[cls + "." + name + ":" + desc] = std::move(fn);
}

std::vector<Slot>& Jvm::getStaticFields(ClassInfo* cls) {
    return staticFields_[cls];
}

bool Jvm::findStaticField(ClassInfo* cls, const std::string& name, const std::string& desc, ClassInfo*& ownerCls, int32_t& slot) {
    std::string key = name + ":" + desc;
    // Walk class hierarchy
    for (ClassInfo* c = cls; c != nullptr; c = c->superClass) {
        auto it = c->staticFieldMap.find(key);
        if (it != c->staticFieldMap.end()) {
            ownerCls = c;
            slot = it->second;
            return true;
        }
        // Check implemented interfaces
        for (const auto& ifName : c->interfaces) {
            ClassInfo* iface = loadClass(ifName);
            if (iface) {
                auto iit = iface->staticFieldMap.find(key);
                if (iit != iface->staticFieldMap.end()) {
                    ownerCls = iface;
                    slot = iit->second;
                    return true;
                }
            }
        }
    }
    return false;
}

int32_t Jvm::findInstanceField(ClassInfo* cls, const std::string& name, const std::string& desc) {
    std::string key = name + ":" + desc;
    for (ClassInfo* c = cls; c != nullptr; c = c->superClass) {
        auto it = c->instanceFieldMap.find(key);
        if (it != c->instanceFieldMap.end()) {
            return it->second;
        }
    }
    return -1;
}

Handle Jvm::allocRawObject(ObjectKind kind, ClassInfo* cls) {
    maybeGc();
    auto obj = std::make_unique<HeapObject>();
    Handle id = nextHandle_++;
    if (nextHandle_ <= 0) nextHandle_ = 1;
    while (heap_.find(id) != heap_.end()) {
        id = nextHandle_++;
        if (nextHandle_ <= 0) nextHandle_ = 1;
    }
    obj->id = id;
    obj->kind = kind;
    obj->cls = cls;
    heap_[id] = std::move(obj);
    return id;
}

Handle Jvm::allocObject(ClassInfo* cls) {
    if (!cls) cls = loadClass("java/lang/Object");
    ensureInitialized(cls);
    Handle h = allocRawObject(ObjectKind::Instance, cls);
    HeapObject* obj = getObject(h);
    obj->fields.assign(cls->instanceFieldCount, Slot::makeInt(0));

    // Initialize reference & long slots with proper kinds across inheritance chain
    for (ClassInfo* c = cls; c != nullptr; c = c->superClass) {
        for (const auto& f : c->fields) {
            if (f.isStatic() || f.slot < 0 || f.slot >= cls->instanceFieldCount) continue;
            if (f.descriptor == "J") obj->fields[f.slot] = Slot::makeLong(0);
            else if (!f.descriptor.empty() && (f.descriptor[0] == 'L' || f.descriptor[0] == '[')) {
                obj->fields[f.slot] = Slot::makeRef(0);
            }
        }
    }
    return h;
}

Handle Jvm::allocObjectByName(const std::string& clsName) {
    return allocObject(loadClass(clsName));
}

Handle Jvm::allocStringUtf8(const std::string& utf8) {
    return allocStringUtf16(utf8ToUtf16(utf8));
}

Handle Jvm::allocStringUtf16(const std::u16string& u16) {
    Handle h = allocRawObject(ObjectKind::StringObj, loadClass("java/lang/String"));
    getObject(h)->strVal = u16;
    return h;
}

Handle Jvm::allocByteArray(int32_t len, bool isBoolean) {
    if (len < 0) len = 0;
    Handle h = allocRawObject(ObjectKind::ByteArray, loadClass("java/lang/Object"));
    HeapObject* o = getObject(h);
    o->arrayTypeName = isBoolean ? "[Z" : "[B";
    o->byteArr.assign(static_cast<size_t>(len), 0);
    return h;
}

Handle Jvm::allocCharArray(int32_t len) {
    if (len < 0) len = 0;
    Handle h = allocRawObject(ObjectKind::CharArray, loadClass("java/lang/Object"));
    HeapObject* o = getObject(h);
    o->arrayTypeName = "[C";
    o->charArr.assign(static_cast<size_t>(len), 0);
    return h;
}

Handle Jvm::allocShortArray(int32_t len) {
    if (len < 0) len = 0;
    Handle h = allocRawObject(ObjectKind::ShortArray, loadClass("java/lang/Object"));
    HeapObject* o = getObject(h);
    o->arrayTypeName = "[S";
    o->shortArr.assign(static_cast<size_t>(len), 0);
    return h;
}

Handle Jvm::allocIntArray(int32_t len) {
    if (len < 0) len = 0;
    Handle h = allocRawObject(ObjectKind::IntArray, loadClass("java/lang/Object"));
    HeapObject* o = getObject(h);
    o->arrayTypeName = "[I";
    o->intArr.assign(static_cast<size_t>(len), 0);
    return h;
}

Handle Jvm::allocLongArray(int32_t len) {
    if (len < 0) len = 0;
    Handle h = allocRawObject(ObjectKind::LongArray, loadClass("java/lang/Object"));
    HeapObject* o = getObject(h);
    o->arrayTypeName = "[J";
    o->longArr.assign(static_cast<size_t>(len), 0);
    return h;
}

Handle Jvm::allocRefArray(const std::string& elemClassOrDesc, int32_t len) {
    if (len < 0) len = 0;
    Handle h = allocRawObject(ObjectKind::RefArray, loadClass("java/lang/Object"));
    HeapObject* o = getObject(h);
    if (!elemClassOrDesc.empty() && elemClassOrDesc[0] == '[') {
        o->arrayTypeName = "[" + elemClassOrDesc;
    } else {
        o->arrayTypeName = "[L" + elemClassOrDesc + ";";
    }
    o->refArr.assign(static_cast<size_t>(len), 0);
    return h;
}

Handle Jvm::allocMultiArray(const std::string& desc, const std::vector<int32_t>& dims, size_t dimIdx) {
    int32_t count = dims[dimIdx];
    if (count < 0) count = 0;

    std::string subDesc = (desc.size() > 1 && desc[0] == '[') ? desc.substr(1) : desc;
    if (dimIdx + 1 == dims.size()) {
        if (subDesc == "B") return allocByteArray(count, false);
        if (subDesc == "Z") return allocByteArray(count, true);
        if (subDesc == "C") return allocCharArray(count);
        if (subDesc == "S") return allocShortArray(count);
        if (subDesc == "I") return allocIntArray(count);
        if (subDesc == "J") return allocLongArray(count);
        Handle h = allocRawObject(ObjectKind::RefArray, loadClass("java/lang/Object"));
        HeapObject* o = getObject(h);
        o->arrayTypeName = desc;
        o->refArr.assign(static_cast<size_t>(count), 0);
        return h;
    }

    TempRootGuard guard(*this);
    Handle arrH = allocRawObject(ObjectKind::RefArray, loadClass("java/lang/Object"));
    guard.add(arrH);
    getObject(arrH)->arrayTypeName = desc;
    getObject(arrH)->refArr.assign(static_cast<size_t>(count), 0);

    for (int32_t i = 0; i < count; ++i) {
        Handle child = allocMultiArray(subDesc, dims, dimIdx + 1);
        getObject(arrH)->refArr[static_cast<size_t>(i)] = child;
    }
    return arrH;
}

HeapObject* Jvm::getObject(Handle h) {
    if (h <= 0) return nullptr;
    auto it = heap_.find(h);
    return (it != heap_.end()) ? it->second.get() : nullptr;
}

std::string Jvm::getStringUtf8(Handle h) {
    HeapObject* o = getObject(h);
    if (!o || o->kind != ObjectKind::StringObj) return "";
    return utf16ToUtf8(o->strVal);
}

std::u16string Jvm::getStringUtf16(Handle h) {
    HeapObject* o = getObject(h);
    if (!o || o->kind != ObjectKind::StringObj) return u"";
    return o->strVal;
}

void Jvm::pinHandle(Handle h) {
    if (h != 0) pinnedHandles_.push_back(h);
}

void Jvm::unpinHandle(Handle h) {
    auto it = std::find(pinnedHandles_.begin(), pinnedHandles_.end(), h);
    if (it != pinnedHandles_.end()) pinnedHandles_.erase(it);
}

void Jvm::maybeGc() {
    if (!gcInProgress_ && heap_.size() >= gcThreshold_) {
        collectGarbage();
        if (heap_.size() >= gcThreshold_ / 2) {
            gcThreshold_ = heap_.size() * 2 + 4096;
        }
    }
}

void Jvm::markHandle(Handle h) {
    if (h <= 0) return;
    std::vector<Handle> worklist;
    worklist.push_back(h);

    auto enqueue = [&](Handle child) {
        if (child <= 0) return;
        auto it = heap_.find(child);
        if (it != heap_.end() && !it->second->marked) {
            worklist.push_back(child);
        }
    };

    while (!worklist.empty()) {
        Handle cur = worklist.back();
        worklist.pop_back();
        auto it = heap_.find(cur);
        if (it == heap_.end() || it->second->marked) continue;
        HeapObject* o = it->second.get();
        o->marked = true;

        for (const auto& s : o->fields) {
            if (s.kind == SlotKind::Ref) enqueue(s.asRef());
        }
        if (o->kind == ObjectKind::RefArray) {
            for (Handle elem : o->refArr) enqueue(elem);
        }
        if (o->native) {
            o->native->markRefs(enqueue);
        }
    }
}

void Jvm::collectGarbage() {
    if (gcInProgress_) return;
    gcInProgress_ = true;

    for (auto& kv : heap_) {
        kv.second->marked = false;
    }

    // 1. Static fields
    for (const auto& kv : staticFields_) {
        for (const auto& s : kv.second) {
            if (s.kind == SlotKind::Ref) markHandle(s.asRef());
        }
    }

    // 2. Active call frames
    for (const CallFrame* f : activeFrames_) {
        for (const auto& s : f->locals) {
            if (s.kind == SlotKind::Ref) markHandle(s.asRef());
        }
        for (int32_t i = 0; i < f->sp && i < static_cast<int32_t>(f->stack.size()); ++i) {
            if (f->stack[i].kind == SlotKind::Ref) markHandle(f->stack[i].asRef());
        }
    }

    // 3. Pinned, temp roots, CP strings, pending exception
    for (Handle h : pinnedHandles_) markHandle(h);
    for (Handle h : tempRoots_) markHandle(h);
    for (const auto& kv : cpStrings_) markHandle(kv.second);
    markHandle(pendingException_);

    // Sweep
    for (auto it = heap_.begin(); it != heap_.end(); ) {
        if (!it->second->marked) {
            it = heap_.erase(it);
        } else {
            ++it;
        }
    }

    gcInProgress_ = false;
}

bool Jvm::isSubclassOf(ClassInfo* sub, const std::string& targetName) {
    if (!sub) return false;
    if (targetName == "java/lang/Object") return true;
    for (ClassInfo* c = sub; c != nullptr; c = c->superClass) {
        if (c->name == targetName) return true;
        for (const auto& iface : c->interfaces) {
            if (iface == targetName) return true;
            ClassInfo* ic = loadClass(iface);
            if (ic && isSubclassOf(ic, targetName)) return true;
        }
    }
    return false;
}

bool Jvm::isInstanceOf(Handle h, const std::string& targetName) {
    HeapObject* o = getObject(h);
    if (!o) return false;
    if (targetName == "java/lang/Object") return true;
    if (o->kind != ObjectKind::Instance && o->kind != ObjectKind::StringObj) {
        // Array check: permissive for compatible array descriptors
        if (!targetName.empty() && targetName[0] == '[') {
            return true;
        }
        return false;
    }
    return isSubclassOf(o->cls, targetName);
}

void Jvm::throwException(const std::string& excClass, const std::string& /*message*/) {
    pendingException_ = allocObjectByName(excClass);
}

Handle Jvm::getCpString(ClassInfo* cls, uint16_t cpIdx) {
    uint64_t key = (static_cast<uint64_t>(reinterpret_cast<uintptr_t>(cls)) << 16) | cpIdx;
    auto it = cpStrings_.find(key);
    if (it != cpStrings_.end()) return it->second;
    const std::string& utf8 = cls->cpUtf8(cls->cp[cpIdx].index1);
    Handle h = allocStringUtf8(utf8);
    cpStrings_[key] = h;
    return h;
}

MethodInfo* Jvm::resolveMethod(ClassInfo* startCls, const std::string& name, const std::string& desc, ClassInfo*& definingCls) {
    std::string key = name + ":" + desc;
    for (ClassInfo* c = startCls; c != nullptr; c = c->superClass) {
        auto it = c->methodMap.find(key);
        if (it != c->methodMap.end()) {
            definingCls = c;
            return it->second;
        }
    }
    definingCls = nullptr;
    return nullptr;
}

NativeMethodFn* Jvm::findNative(ClassInfo* cls, const std::string& fallbackClsName, const std::string& name, const std::string& desc) {
    std::string suffix = "." + name + ":" + desc;
    for (ClassInfo* c = cls; c != nullptr; c = c->superClass) {
        auto it = natives_.find(c->name + suffix);
        if (it != natives_.end()) return &it->second;
        for (const auto& iface : c->interfaces) {
            auto iit = natives_.find(iface + suffix);
            if (iit != natives_.end()) return &iit->second;
        }
    }
    if (!fallbackClsName.empty()) {
        auto it = natives_.find(fallbackClsName + suffix);
        if (it != natives_.end()) return &it->second;
    }
    return nullptr;
}

bool Jvm::handleExceptionInFrame(CallFrame& frame, uint32_t throwPc) {
    if (!hasPendingException()) return false;
    Handle exc = pendingException_;
    for (const auto& h : frame.method->exceptionTable) {
        if (throwPc >= h.startPc && throwPc < h.endPc) {
            if (h.catchTypeName.empty() || isInstanceOf(exc, h.catchTypeName)) {
                pendingException_ = 0;
                frame.sp = 0;
                frame.pushRef(exc);
                frame.pc = h.handlerPc;
                return true;
            }
        }
    }
    return false;
}

NativeCallResult Jvm::invokeVirtualByName(Handle target, const std::string& name, const std::string& desc, const std::vector<Slot>& extraArgs) {
    HeapObject* obj = getObject(target);
    if (!obj) return {};
    std::vector<Slot> args;
    args.reserve(1 + extraArgs.size());
    args.push_back(Slot::makeRef(target));
    for (const auto& a : extraArgs) args.push_back(a);

    ClassInfo* defCls = nullptr;
    MethodInfo* m = resolveMethod(obj->cls, name, desc, defCls);
    if (m && !m->code.empty()) {
        return invokeMethod(defCls, m, args);
    }
    NativeMethodFn* nf = findNative(obj->cls, obj->cls ? obj->cls->name : "", name, desc);
    if (nf) {
        return (*nf)(*this, args);
    }
    return {};
}

NativeCallResult Jvm::invokeStaticByName(const std::string& clsName, const std::string& name, const std::string& desc, const std::vector<Slot>& args) {
    ClassInfo* cls = loadClass(clsName);
    if (!cls) return {};
    ensureInitialized(cls);
    ClassInfo* defCls = nullptr;
    MethodInfo* m = resolveMethod(cls, name, desc, defCls);
    if (m && !m->code.empty()) {
        return invokeMethod(defCls, m, args);
    }
    NativeMethodFn* nf = findNative(cls, clsName, name, desc);
    if (nf) {
        return (*nf)(*this, args);
    }
    return {};
}

bool Jvm::dispatchInvoke(uint8_t op, CallFrame& frame, uint16_t cpIdx) {
    std::string clsName, methodName, desc;
    frame.cls->cpMemberRef(cpIdx, clsName, methodName, desc);

    bool retVal = false, retWide = false;
    int argSlots = countDescriptorArgSlots(desc, retVal, retWide);
    int totalSlots = argSlots + (op == 0xB8 ? 0 : 1);

    std::vector<Slot> args(totalSlots);
    for (int i = totalSlots - 1; i >= 0; --i) {
        args[i] = frame.pop();
    }

    NativeCallResult res{};

    if (op == 0xB8) { // invokestatic
        ClassInfo* targetCls = loadClass(clsName);
        ensureInitialized(targetCls);
        ClassInfo* defCls = nullptr;
        MethodInfo* m = resolveMethod(targetCls, methodName, desc, defCls);
        if (m && !m->code.empty()) {
            res = invokeMethod(defCls, m, args);
        } else {
            NativeMethodFn* nf = findNative(targetCls, clsName, methodName, desc);
            if (nf) {
                res = (*nf)(*this, args);
            } else {
                platform::logError("Unimplemented static method: %s.%s%s", clsName.c_str(), methodName.c_str(), desc.c_str());
                return false;
            }
        }
    } else if (op == 0xB7) { // invokespecial
        Handle thisRef = args[0].asRef();
        if (thisRef == 0) {
            throwException("java/lang/NullPointerException");
            return false;
        }
        ClassInfo* targetCls = loadClass(clsName);
        ClassInfo* defCls = nullptr;
        MethodInfo* m = resolveMethod(targetCls, methodName, desc, defCls);
        if (m && !m->code.empty()) {
            res = invokeMethod(defCls, m, args);
        } else {
            NativeMethodFn* nf = findNative(targetCls, clsName, methodName, desc);
            if (nf) {
                res = (*nf)(*this, args);
            } else if (methodName == "<init>" && desc == "()V") {
                // Default empty constructor for native base classes
            } else {
                platform::logError("Unimplemented special method: %s.%s%s", clsName.c_str(), methodName.c_str(), desc.c_str());
                return false;
            }
        }
    } else { // invokevirtual (0xB6) or invokeinterface (0xB9)
        Handle thisRef = args[0].asRef();
        HeapObject* obj = getObject(thisRef);
        if (!obj) {
            throwException("java/lang/NullPointerException");
            return false;
        }
        ClassInfo* defCls = nullptr;
        MethodInfo* m = resolveMethod(obj->cls, methodName, desc, defCls);
        if (m && !m->code.empty()) {
            res = invokeMethod(defCls, m, args);
        } else {
            NativeMethodFn* nf = findNative(obj->cls, clsName, methodName, desc);
            if (nf) {
                res = (*nf)(*this, args);
            } else {
                platform::logError("Unimplemented virtual/iface method: %s.%s%s (runtime %s)",
                                   clsName.c_str(), methodName.c_str(), desc.c_str(),
                                   obj->cls ? obj->cls->name.c_str() : "null");
                return false;
            }
        }
    }

    if (hasPendingException()) {
        return false;
    }

    if (retVal) {
        if (retWide) {
            frame.pushLong(res.ret.asLong());
        } else {
            frame.push(res.ret);
        }
    }
    return true;
}

NativeCallResult Jvm::invokeMethod(ClassInfo* cls, MethodInfo* method, const std::vector<Slot>& args) {
    NativeCallResult result{};
    if (!cls || !method || method->code.empty()) return result;

    CallFrame frame;
    frame.cls = cls;
    frame.method = method;
    frame.locals.assign(std::max<size_t>(method->maxLocals, args.size()) + 2, Slot::makeInt(0));
    frame.stack.assign(method->maxStack + 8, Slot::makeInt(0));
    frame.sp = 0;
    frame.pc = 0;

    for (size_t i = 0; i < args.size(); ++i) {
        frame.locals[i] = args[i];
    }

    activeFrames_.push_back(&frame);
    struct FramePopper {
        std::vector<CallFrame*>& s;
        ~FramePopper() { s.pop_back(); }
    } popper{activeFrames_};

    const uint8_t* code = method->code.data();
    const uint32_t codeLen = static_cast<uint32_t>(method->code.size());

    while (frame.pc < codeLen && !stopRequested_) {
        uint32_t opPc = frame.pc;
        uint8_t op = code[frame.pc++];

        switch (op) {
            case 0x00: break; // nop
            case 0x01: frame.pushRef(0); break; // aconst_null
            case 0x02: frame.pushInt(-1); break;
            case 0x03: frame.pushInt(0); break;
            case 0x04: frame.pushInt(1); break;
            case 0x05: frame.pushInt(2); break;
            case 0x06: frame.pushInt(3); break;
            case 0x07: frame.pushInt(4); break;
            case 0x08: frame.pushInt(5); break;
            case 0x09: frame.pushLong(0); break;
            case 0x0A: frame.pushLong(1); break;

            case 0x10: { // bipush
                int8_t v = static_cast<int8_t>(code[frame.pc++]);
                frame.pushInt(static_cast<int32_t>(v));
                break;
            }
            case 0x11: { // sipush
                int16_t v = readS16BE(code + frame.pc);
                frame.pc += 2;
                frame.pushInt(static_cast<int32_t>(v));
                break;
            }
            case 0x12: // ldc
            case 0x13: { // ldc_w
                uint16_t idx = (op == 0x12) ? code[frame.pc++] : (frame.pc += 2, readU16BE(code + frame.pc - 2));
                const auto& e = cls->cp[idx];
                if (e.tag == 3 || e.tag == 4) frame.pushInt(e.intVal);
                else if (e.tag == 8) frame.pushRef(getCpString(cls, idx));
                else frame.pushRef(0);
                break;
            }
            case 0x14: { // ldc2_w
                uint16_t idx = readU16BE(code + frame.pc);
                frame.pc += 2;
                frame.pushLong(cls->cp[idx].longVal);
                break;
            }

            case 0x15: { uint8_t i = code[frame.pc++]; frame.pushInt(frame.locals[i].asInt()); break; }
            case 0x16: { uint8_t i = code[frame.pc++]; frame.pushLong(frame.locals[i].asLong()); break; }
            case 0x19: { uint8_t i = code[frame.pc++]; frame.pushRef(frame.locals[i].asRef()); break; }

            case 0x1A: frame.pushInt(frame.locals[0].asInt()); break;
            case 0x1B: frame.pushInt(frame.locals[1].asInt()); break;
            case 0x1C: frame.pushInt(frame.locals[2].asInt()); break;
            case 0x1D: frame.pushInt(frame.locals[3].asInt()); break;

            case 0x1E: frame.pushLong(frame.locals[0].asLong()); break;
            case 0x1F: frame.pushLong(frame.locals[1].asLong()); break;
            case 0x20: frame.pushLong(frame.locals[2].asLong()); break;
            case 0x21: frame.pushLong(frame.locals[3].asLong()); break;

            case 0x2A: frame.pushRef(frame.locals[0].asRef()); break;
            case 0x2B: frame.pushRef(frame.locals[1].asRef()); break;
            case 0x2C: frame.pushRef(frame.locals[2].asRef()); break;
            case 0x2D: frame.pushRef(frame.locals[3].asRef()); break;

            case 0x2E: { // iaload
                int32_t idx = frame.popInt();
                HeapObject* arr = getObject(frame.popRef());
                if (!arr || idx < 0 || static_cast<size_t>(idx) >= arr->intArr.size()) {
                    throwException(arr ? "java/lang/ArrayIndexOutOfBoundsException" : "java/lang/NullPointerException");
                    goto check_exc;
                }
                frame.pushInt(arr->intArr[idx]);
                break;
            }
            case 0x2F: { // laload
                int32_t idx = frame.popInt();
                HeapObject* arr = getObject(frame.popRef());
                if (!arr || idx < 0 || static_cast<size_t>(idx) >= arr->longArr.size()) {
                    throwException(arr ? "java/lang/ArrayIndexOutOfBoundsException" : "java/lang/NullPointerException");
                    goto check_exc;
                }
                frame.pushLong(arr->longArr[idx]);
                break;
            }
            case 0x32: { // aaload
                int32_t idx = frame.popInt();
                HeapObject* arr = getObject(frame.popRef());
                if (!arr || idx < 0 || static_cast<size_t>(idx) >= arr->refArr.size()) {
                    throwException(arr ? "java/lang/ArrayIndexOutOfBoundsException" : "java/lang/NullPointerException");
                    goto check_exc;
                }
                frame.pushRef(arr->refArr[idx]);
                break;
            }
            case 0x33: { // baload
                int32_t idx = frame.popInt();
                HeapObject* arr = getObject(frame.popRef());
                if (!arr || idx < 0 || static_cast<size_t>(idx) >= arr->byteArr.size()) {
                    throwException(arr ? "java/lang/ArrayIndexOutOfBoundsException" : "java/lang/NullPointerException");
                    goto check_exc;
                }
                frame.pushInt(static_cast<int32_t>(arr->byteArr[idx]));
                break;
            }
            case 0x34: { // caload
                int32_t idx = frame.popInt();
                HeapObject* arr = getObject(frame.popRef());
                if (!arr || idx < 0 || static_cast<size_t>(idx) >= arr->charArr.size()) {
                    throwException(arr ? "java/lang/ArrayIndexOutOfBoundsException" : "java/lang/NullPointerException");
                    goto check_exc;
                }
                frame.pushInt(static_cast<int32_t>(arr->charArr[idx]));
                break;
            }
            case 0x35: { // saload
                int32_t idx = frame.popInt();
                HeapObject* arr = getObject(frame.popRef());
                if (!arr || idx < 0 || static_cast<size_t>(idx) >= arr->shortArr.size()) {
                    throwException(arr ? "java/lang/ArrayIndexOutOfBoundsException" : "java/lang/NullPointerException");
                    goto check_exc;
                }
                frame.pushInt(static_cast<int32_t>(arr->shortArr[idx]));
                break;
            }

            case 0x36: { uint8_t i = code[frame.pc++]; frame.locals[i] = Slot::makeInt(frame.popInt()); break; }
            case 0x37: { uint8_t i = code[frame.pc++]; frame.locals[i] = Slot::makeLong(frame.popLong()); frame.locals[i + 1] = Slot::makeLongHigh(); break; }
            case 0x3A: { uint8_t i = code[frame.pc++]; frame.locals[i] = Slot::makeRef(frame.popRef()); break; }

            case 0x3B: frame.locals[0] = Slot::makeInt(frame.popInt()); break;
            case 0x3C: frame.locals[1] = Slot::makeInt(frame.popInt()); break;
            case 0x3D: frame.locals[2] = Slot::makeInt(frame.popInt()); break;
            case 0x3E: frame.locals[3] = Slot::makeInt(frame.popInt()); break;

            case 0x3F: frame.locals[0] = Slot::makeLong(frame.popLong()); frame.locals[1] = Slot::makeLongHigh(); break;
            case 0x40: frame.locals[1] = Slot::makeLong(frame.popLong()); frame.locals[2] = Slot::makeLongHigh(); break;
            case 0x41: frame.locals[2] = Slot::makeLong(frame.popLong()); frame.locals[3] = Slot::makeLongHigh(); break;
            case 0x42: frame.locals[3] = Slot::makeLong(frame.popLong()); frame.locals[4] = Slot::makeLongHigh(); break;

            case 0x4B: frame.locals[0] = Slot::makeRef(frame.popRef()); break;
            case 0x4C: frame.locals[1] = Slot::makeRef(frame.popRef()); break;
            case 0x4D: frame.locals[2] = Slot::makeRef(frame.popRef()); break;
            case 0x4E: frame.locals[3] = Slot::makeRef(frame.popRef()); break;

            case 0x4F: { // iastore
                int32_t v = frame.popInt();
                int32_t idx = frame.popInt();
                HeapObject* arr = getObject(frame.popRef());
                if (!arr || idx < 0 || static_cast<size_t>(idx) >= arr->intArr.size()) {
                    throwException(arr ? "java/lang/ArrayIndexOutOfBoundsException" : "java/lang/NullPointerException");
                    goto check_exc;
                }
                arr->intArr[idx] = v;
                break;
            }
            case 0x50: { // lastore
                int64_t v = frame.popLong();
                int32_t idx = frame.popInt();
                HeapObject* arr = getObject(frame.popRef());
                if (!arr || idx < 0 || static_cast<size_t>(idx) >= arr->longArr.size()) {
                    throwException(arr ? "java/lang/ArrayIndexOutOfBoundsException" : "java/lang/NullPointerException");
                    goto check_exc;
                }
                arr->longArr[idx] = v;
                break;
            }
            case 0x53: { // aastore
                Handle v = frame.popRef();
                int32_t idx = frame.popInt();
                HeapObject* arr = getObject(frame.popRef());
                if (!arr || idx < 0 || static_cast<size_t>(idx) >= arr->refArr.size()) {
                    throwException(arr ? "java/lang/ArrayIndexOutOfBoundsException" : "java/lang/NullPointerException");
                    goto check_exc;
                }
                arr->refArr[idx] = v;
                break;
            }
            case 0x54: { // bastore
                int32_t v = frame.popInt();
                int32_t idx = frame.popInt();
                HeapObject* arr = getObject(frame.popRef());
                if (!arr || idx < 0 || static_cast<size_t>(idx) >= arr->byteArr.size()) {
                    throwException(arr ? "java/lang/ArrayIndexOutOfBoundsException" : "java/lang/NullPointerException");
                    goto check_exc;
                }
                arr->byteArr[idx] = static_cast<int8_t>(v);
                break;
            }
            case 0x55: { // castore
                int32_t v = frame.popInt();
                int32_t idx = frame.popInt();
                HeapObject* arr = getObject(frame.popRef());
                if (!arr || idx < 0 || static_cast<size_t>(idx) >= arr->charArr.size()) {
                    throwException(arr ? "java/lang/ArrayIndexOutOfBoundsException" : "java/lang/NullPointerException");
                    goto check_exc;
                }
                arr->charArr[idx] = static_cast<uint16_t>(v);
                break;
            }
            case 0x56: { // sastore
                int32_t v = frame.popInt();
                int32_t idx = frame.popInt();
                HeapObject* arr = getObject(frame.popRef());
                if (!arr || idx < 0 || static_cast<size_t>(idx) >= arr->shortArr.size()) {
                    throwException(arr ? "java/lang/ArrayIndexOutOfBoundsException" : "java/lang/NullPointerException");
                    goto check_exc;
                }
                arr->shortArr[idx] = static_cast<int16_t>(v);
                break;
            }

            case 0x57: frame.sp -= 1; break; // pop
            case 0x58: frame.sp -= 2; break; // pop2
            case 0x59: { // dup
                Slot v = frame.stack[frame.sp - 1];
                frame.push(v);
                break;
            }
            case 0x5A: { // dup_x1
                Slot v1 = frame.pop();
                Slot v2 = frame.pop();
                frame.push(v1);
                frame.push(v2);
                frame.push(v1);
                break;
            }
            case 0x5B: { // dup_x2
                Slot v1 = frame.pop();
                Slot v2 = frame.pop();
                Slot v3 = frame.pop();
                frame.push(v1);
                frame.push(v3);
                frame.push(v2);
                frame.push(v1);
                break;
            }
            case 0x5C: { // dup2
                Slot v1 = frame.stack[frame.sp - 1];
                Slot v2 = frame.stack[frame.sp - 2];
                frame.push(v2);
                frame.push(v1);
                break;
            }
            case 0x5D: { // dup2_x1
                Slot v1 = frame.pop();
                Slot v2 = frame.pop();
                Slot v3 = frame.pop();
                frame.push(v2);
                frame.push(v1);
                frame.push(v3);
                frame.push(v2);
                frame.push(v1);
                break;
            }
            case 0x5E: { // dup2_x2
                Slot v1 = frame.pop();
                Slot v2 = frame.pop();
                Slot v3 = frame.pop();
                Slot v4 = frame.pop();
                frame.push(v2);
                frame.push(v1);
                frame.push(v4);
                frame.push(v3);
                frame.push(v2);
                frame.push(v1);
                break;
            }
            case 0x5F: { // swap
                Slot v1 = frame.pop();
                Slot v2 = frame.pop();
                frame.push(v1);
                frame.push(v2);
                break;
            }

            // Arithmetic (int & long)
            case 0x60: { int32_t b = frame.popInt(), a = frame.popInt(); frame.pushInt(static_cast<int32_t>(static_cast<uint32_t>(a) + static_cast<uint32_t>(b))); break; }
            case 0x61: { int64_t b = frame.popLong(), a = frame.popLong(); frame.pushLong(static_cast<int64_t>(static_cast<uint64_t>(a) + static_cast<uint64_t>(b))); break; }
            case 0x64: { int32_t b = frame.popInt(), a = frame.popInt(); frame.pushInt(static_cast<int32_t>(static_cast<uint32_t>(a) - static_cast<uint32_t>(b))); break; }
            case 0x65: { int64_t b = frame.popLong(), a = frame.popLong(); frame.pushLong(static_cast<int64_t>(static_cast<uint64_t>(a) - static_cast<uint64_t>(b))); break; }
            case 0x68: { int32_t b = frame.popInt(), a = frame.popInt(); frame.pushInt(static_cast<int32_t>(static_cast<uint32_t>(a) * static_cast<uint32_t>(b))); break; }
            case 0x69: { int64_t b = frame.popLong(), a = frame.popLong(); frame.pushLong(static_cast<int64_t>(static_cast<uint64_t>(a) * static_cast<uint64_t>(b))); break; }
            case 0x6C: { // idiv
                int32_t b = frame.popInt(), a = frame.popInt();
                if (b == 0) { throwException("java/lang/ArithmeticException"); goto check_exc; }
                frame.pushInt((a == INT32_MIN && b == -1) ? INT32_MIN : (a / b));
                break;
            }
            case 0x6D: { // ldiv
                int64_t b = frame.popLong(), a = frame.popLong();
                if (b == 0) { throwException("java/lang/ArithmeticException"); goto check_exc; }
                frame.pushLong((a == INT64_MIN && b == -1) ? INT64_MIN : (a / b));
                break;
            }
            case 0x70: { // irem
                int32_t b = frame.popInt(), a = frame.popInt();
                if (b == 0) { throwException("java/lang/ArithmeticException"); goto check_exc; }
                frame.pushInt((a == INT32_MIN && b == -1) ? 0 : (a % b));
                break;
            }
            case 0x71: { // lrem
                int64_t b = frame.popLong(), a = frame.popLong();
                if (b == 0) { throwException("java/lang/ArithmeticException"); goto check_exc; }
                frame.pushLong((a == INT64_MIN && b == -1) ? 0 : (a % b));
                break;
            }
            case 0x74: { int32_t a = frame.popInt(); frame.pushInt(static_cast<int32_t>(-static_cast<uint32_t>(a))); break; }
            case 0x75: { int64_t a = frame.popLong(); frame.pushLong(static_cast<int64_t>(-static_cast<uint64_t>(a))); break; }

            case 0x78: { int32_t s = frame.popInt() & 31; uint32_t a = static_cast<uint32_t>(frame.popInt()); frame.pushInt(static_cast<int32_t>(a << s)); break; }
            case 0x79: { int32_t s = frame.popInt() & 63; uint64_t a = static_cast<uint64_t>(frame.popLong()); frame.pushLong(static_cast<int64_t>(a << s)); break; }
            case 0x7A: { int32_t s = frame.popInt() & 31; int32_t a = frame.popInt(); frame.pushInt(a >> s); break; }
            case 0x7B: { int32_t s = frame.popInt() & 63; int64_t a = frame.popLong(); frame.pushLong(a >> s); break; }
            case 0x7C: { int32_t s = frame.popInt() & 31; uint32_t a = static_cast<uint32_t>(frame.popInt()); frame.pushInt(static_cast<int32_t>(a >> s)); break; }
            case 0x7D: { int32_t s = frame.popInt() & 63; uint64_t a = static_cast<uint64_t>(frame.popLong()); frame.pushLong(static_cast<int64_t>(a >> s)); break; }

            case 0x7E: { int32_t b = frame.popInt(), a = frame.popInt(); frame.pushInt(a & b); break; }
            case 0x7F: { int64_t b = frame.popLong(), a = frame.popLong(); frame.pushLong(a & b); break; }
            case 0x80: { int32_t b = frame.popInt(), a = frame.popInt(); frame.pushInt(a | b); break; }
            case 0x81: { int64_t b = frame.popLong(), a = frame.popLong(); frame.pushLong(a | b); break; }
            case 0x82: { int32_t b = frame.popInt(), a = frame.popInt(); frame.pushInt(a ^ b); break; }
            case 0x83: { int64_t b = frame.popLong(), a = frame.popLong(); frame.pushLong(a ^ b); break; }

            case 0x84: { // iinc
                uint8_t idx = code[frame.pc++];
                int8_t inc = static_cast<int8_t>(code[frame.pc++]);
                frame.locals[idx] = Slot::makeInt(frame.locals[idx].asInt() + inc);
                break;
            }

            // Conversions
            case 0x85: { int32_t v = frame.popInt(); frame.pushLong(static_cast<int64_t>(v)); break; } // i2l
            case 0x88: { int64_t v = frame.popLong(); frame.pushInt(static_cast<int32_t>(v)); break; } // l2i
            case 0x91: { int32_t v = frame.popInt(); frame.pushInt(static_cast<int32_t>(static_cast<int8_t>(v))); break; } // i2b
            case 0x92: { int32_t v = frame.popInt(); frame.pushInt(static_cast<int32_t>(static_cast<uint16_t>(v))); break; } // i2c
            case 0x93: { int32_t v = frame.popInt(); frame.pushInt(static_cast<int32_t>(static_cast<int16_t>(v))); break; } // i2s

            case 0x94: { // lcmp
                int64_t b = frame.popLong();
                int64_t a = frame.popLong();
                frame.pushInt((a > b) ? 1 : (a < b ? -1 : 0));
                break;
            }

            // Branches
            case 0x99: { int16_t off = readS16BE(code + frame.pc); frame.pc += 2; if (frame.popInt() == 0) frame.pc = opPc + off; break; }
            case 0x9A: { int16_t off = readS16BE(code + frame.pc); frame.pc += 2; if (frame.popInt() != 0) frame.pc = opPc + off; break; }
            case 0x9B: { int16_t off = readS16BE(code + frame.pc); frame.pc += 2; if (frame.popInt() < 0)  frame.pc = opPc + off; break; }
            case 0x9C: { int16_t off = readS16BE(code + frame.pc); frame.pc += 2; if (frame.popInt() >= 0) frame.pc = opPc + off; break; }
            case 0x9D: { int16_t off = readS16BE(code + frame.pc); frame.pc += 2; if (frame.popInt() > 0)  frame.pc = opPc + off; break; }
            case 0x9E: { int16_t off = readS16BE(code + frame.pc); frame.pc += 2; if (frame.popInt() <= 0) frame.pc = opPc + off; break; }

            case 0x9F: { int16_t off = readS16BE(code + frame.pc); frame.pc += 2; int32_t b = frame.popInt(), a = frame.popInt(); if (a == b) frame.pc = opPc + off; break; }
            case 0xA0: { int16_t off = readS16BE(code + frame.pc); frame.pc += 2; int32_t b = frame.popInt(), a = frame.popInt(); if (a != b) frame.pc = opPc + off; break; }
            case 0xA1: { int16_t off = readS16BE(code + frame.pc); frame.pc += 2; int32_t b = frame.popInt(), a = frame.popInt(); if (a < b)  frame.pc = opPc + off; break; }
            case 0xA2: { int16_t off = readS16BE(code + frame.pc); frame.pc += 2; int32_t b = frame.popInt(), a = frame.popInt(); if (a >= b) frame.pc = opPc + off; break; }
            case 0xA3: { int16_t off = readS16BE(code + frame.pc); frame.pc += 2; int32_t b = frame.popInt(), a = frame.popInt(); if (a > b)  frame.pc = opPc + off; break; }
            case 0xA4: { int16_t off = readS16BE(code + frame.pc); frame.pc += 2; int32_t b = frame.popInt(), a = frame.popInt(); if (a <= b) frame.pc = opPc + off; break; }

            case 0xA5: { int16_t off = readS16BE(code + frame.pc); frame.pc += 2; Handle b = frame.popRef(), a = frame.popRef(); if (a == b) frame.pc = opPc + off; break; }
            case 0xA6: { int16_t off = readS16BE(code + frame.pc); frame.pc += 2; Handle b = frame.popRef(), a = frame.popRef(); if (a != b) frame.pc = opPc + off; break; }
            case 0xA7: { int16_t off = readS16BE(code + frame.pc); frame.pc = opPc + off; break; } // goto
            case 0xC8: { int32_t off = readS32BE(code + frame.pc); frame.pc = opPc + off; break; } // goto_w

            case 0xAA: { // tableswitch
                uint32_t pad = (4 - ((opPc + 1) & 3)) & 3;
                uint32_t p = opPc + 1 + pad;
                int32_t dflt = readS32BE(code + p);
                int32_t lo = readS32BE(code + p + 4);
                int32_t hi = readS32BE(code + p + 8);
                int32_t key = frame.popInt();
                if (key < lo || key > hi) {
                    frame.pc = opPc + dflt;
                } else {
                    int32_t off = readS32BE(code + p + 12 + (key - lo) * 4);
                    frame.pc = opPc + off;
                }
                break;
            }
            case 0xAB: { // lookupswitch
                uint32_t pad = (4 - ((opPc + 1) & 3)) & 3;
                uint32_t p = opPc + 1 + pad;
                int32_t dflt = readS32BE(code + p);
                int32_t npairs = readS32BE(code + p + 4);
                int32_t key = frame.popInt();
                int32_t targetOff = dflt;
                for (int32_t i = 0; i < npairs; ++i) {
                    int32_t match = readS32BE(code + p + 8 + i * 8);
                    if (match == key) {
                        targetOff = readS32BE(code + p + 12 + i * 8);
                        break;
                    }
                }
                frame.pc = opPc + targetOff;
                break;
            }

            // Returns
            case 0xAC: result.hasRet = true; result.ret = Slot::makeInt(frame.popInt()); return result;
            case 0xAD: result.hasRet = true; result.isWide = true; result.ret = Slot::makeLong(frame.popLong()); return result;
            case 0xB0: result.hasRet = true; result.ret = Slot::makeRef(frame.popRef()); return result;
            case 0xB1: return result;

            // Fields
            case 0xB2: { // getstatic
                uint16_t idx = readU16BE(code + frame.pc);
                frame.pc += 2;
                std::string fCls, fName, fDesc;
                cls->cpMemberRef(idx, fCls, fName, fDesc);
                ClassInfo* targetCls = loadClass(fCls);
                ensureInitialized(targetCls);
                ClassInfo* owner = nullptr;
                int32_t slot = -1;
                if (findStaticField(targetCls, fName, fDesc, owner, slot)) {
                    ensureInitialized(owner);
                    const Slot& val = staticFields_[owner][slot];
                    if (fDesc == "J") frame.pushLong(val.asLong());
                    else frame.push(val);
                } else {
                    // Check native static field (e.g. java/lang/System.out)
                    NativeMethodFn* nf = findNative(targetCls, fCls, "$get_" + fName, fDesc);
                    if (nf) {
                        auto r = (*nf)(*this, {});
                        frame.push(r.ret);
                    } else {
                        platform::logError("Missing static field %s.%s:%s", fCls.c_str(), fName.c_str(), fDesc.c_str());
                        frame.pushRef(0);
                    }
                }
                break;
            }
            case 0xB3: { // putstatic
                uint16_t idx = readU16BE(code + frame.pc);
                frame.pc += 2;
                std::string fCls, fName, fDesc;
                cls->cpMemberRef(idx, fCls, fName, fDesc);
                ClassInfo* targetCls = loadClass(fCls);
                ensureInitialized(targetCls);
                ClassInfo* owner = nullptr;
                int32_t slot = -1;
                Slot val = (fDesc == "J") ? Slot::makeLong(frame.popLong()) : frame.pop();
                if (findStaticField(targetCls, fName, fDesc, owner, slot)) {
                    ensureInitialized(owner);
                    staticFields_[owner][slot] = val;
                }
                break;
            }
            case 0xB4: { // getfield
                uint16_t idx = readU16BE(code + frame.pc);
                frame.pc += 2;
                std::string fCls, fName, fDesc;
                cls->cpMemberRef(idx, fCls, fName, fDesc);
                HeapObject* obj = getObject(frame.popRef());
                if (!obj) { throwException("java/lang/NullPointerException"); goto check_exc; }
                ClassInfo* refCls = loadClass(fCls);
                int32_t slot = findInstanceField(refCls ? refCls : obj->cls, fName, fDesc);
                if (slot >= 0 && slot < static_cast<int32_t>(obj->fields.size())) {
                    if (fDesc == "J") frame.pushLong(obj->fields[slot].asLong());
                    else frame.push(obj->fields[slot]);
                } else {
                    if (fDesc == "J") frame.pushLong(0);
                    else frame.pushInt(0);
                }
                break;
            }
            case 0xB5: { // putfield
                uint16_t idx = readU16BE(code + frame.pc);
                frame.pc += 2;
                std::string fCls, fName, fDesc;
                cls->cpMemberRef(idx, fCls, fName, fDesc);
                Slot val = (fDesc == "J") ? Slot::makeLong(frame.popLong()) : frame.pop();
                HeapObject* obj = getObject(frame.popRef());
                if (!obj) { throwException("java/lang/NullPointerException"); goto check_exc; }
                ClassInfo* refCls = loadClass(fCls);
                int32_t slot = findInstanceField(refCls ? refCls : obj->cls, fName, fDesc);
                if (slot >= 0 && slot < static_cast<int32_t>(obj->fields.size())) {
                    obj->fields[slot] = val;
                }
                break;
            }

            // Invocations
            case 0xB6:
            case 0xB7:
            case 0xB8: {
                uint16_t idx = readU16BE(code + frame.pc);
                frame.pc += 2;
                dispatchInvoke(op, frame, idx);
                goto check_exc;
            }
            case 0xB9: { // invokeinterface
                uint16_t idx = readU16BE(code + frame.pc);
                frame.pc += 4; // idx(2) + count(1) + 0(1)
                dispatchInvoke(op, frame, idx);
                goto check_exc;
            }

            // Object & Array creation
            case 0xBB: { // new
                uint16_t idx = readU16BE(code + frame.pc);
                frame.pc += 2;
                ClassInfo* c = loadClass(cls->cpClassName(idx));
                frame.pushRef(allocObject(c));
                break;
            }
            case 0xBC: { // newarray
                uint8_t atype = code[frame.pc++];
                int32_t count = frame.popInt();
                switch (atype) {
                    case 4: frame.pushRef(allocByteArray(count, true)); break;
                    case 5: frame.pushRef(allocCharArray(count)); break;
                    case 8: frame.pushRef(allocByteArray(count, false)); break;
                    case 9: frame.pushRef(allocShortArray(count)); break;
                    case 10: frame.pushRef(allocIntArray(count)); break;
                    case 11: frame.pushRef(allocLongArray(count)); break;
                    default: frame.pushRef(allocIntArray(count)); break;
                }
                break;
            }
            case 0xBD: { // anewarray
                uint16_t idx = readU16BE(code + frame.pc);
                frame.pc += 2;
                int32_t count = frame.popInt();
                frame.pushRef(allocRefArray(cls->cpClassName(idx), count));
                break;
            }
            case 0xBE: { // arraylength
                HeapObject* arr = getObject(frame.popRef());
                if (!arr) { throwException("java/lang/NullPointerException"); goto check_exc; }
                int32_t len = 0;
                switch (arr->kind) {
                    case ObjectKind::ByteArray: len = static_cast<int32_t>(arr->byteArr.size()); break;
                    case ObjectKind::CharArray: len = static_cast<int32_t>(arr->charArr.size()); break;
                    case ObjectKind::ShortArray: len = static_cast<int32_t>(arr->shortArr.size()); break;
                    case ObjectKind::IntArray: len = static_cast<int32_t>(arr->intArr.size()); break;
                    case ObjectKind::LongArray: len = static_cast<int32_t>(arr->longArr.size()); break;
                    case ObjectKind::RefArray: len = static_cast<int32_t>(arr->refArr.size()); break;
                    default: break;
                }
                frame.pushInt(len);
                break;
            }
            case 0xBF: { // athrow
                Handle exc = frame.popRef();
                pendingException_ = exc ? exc : allocObjectByName("java/lang/NullPointerException");
                goto check_exc;
            }
            case 0xC0: { // checkcast
                uint16_t idx = readU16BE(code + frame.pc);
                frame.pc += 2;
                Handle h = frame.stack[frame.sp - 1].asRef();
                if (h != 0 && !isInstanceOf(h, cls->cpClassName(idx))) {
                    throwException("java/lang/ClassCastException");
                    goto check_exc;
                }
                break;
            }
            case 0xC1: { // instanceof
                uint16_t idx = readU16BE(code + frame.pc);
                frame.pc += 2;
                Handle h = frame.popRef();
                frame.pushInt((h != 0 && isInstanceOf(h, cls->cpClassName(idx))) ? 1 : 0);
                break;
            }
            case 0xC2:
            case 0xC3: { // monitorenter / monitorexit (single-threaded)
                (void)frame.popRef();
                break;
            }
            case 0xC4: { // wide
                uint8_t wop = code[frame.pc++];
                uint16_t idx = readU16BE(code + frame.pc);
                frame.pc += 2;
                if (wop == 0x84) {
                    int16_t inc = readS16BE(code + frame.pc);
                    frame.pc += 2;
                    frame.locals[idx] = Slot::makeInt(frame.locals[idx].asInt() + inc);
                } else if (wop == 0x15) {
                    frame.pushInt(frame.locals[idx].asInt());
                } else if (wop == 0x16) {
                    frame.pushLong(frame.locals[idx].asLong());
                } else if (wop == 0x19) {
                    frame.pushRef(frame.locals[idx].asRef());
                } else if (wop == 0x36) {
                    frame.locals[idx] = Slot::makeInt(frame.popInt());
                } else if (wop == 0x37) {
                    frame.locals[idx] = Slot::makeLong(frame.popLong());
                    frame.locals[idx + 1] = Slot::makeLongHigh();
                } else if (wop == 0x3A) {
                    frame.locals[idx] = Slot::makeRef(frame.popRef());
                }
                break;
            }
            case 0xC5: { // multianewarray
                uint16_t idx = readU16BE(code + frame.pc);
                uint8_t dimsCount = code[frame.pc + 2];
                frame.pc += 3;
                std::vector<int32_t> dims(dimsCount);
                for (int i = dimsCount - 1; i >= 0; --i) {
                    dims[i] = frame.popInt();
                }
                frame.pushRef(allocMultiArray(cls->cpClassName(idx), dims, 0));
                break;
            }
            case 0xC6: { // ifnull
                int16_t off = readS16BE(code + frame.pc);
                frame.pc += 2;
                if (frame.popRef() == 0) frame.pc = opPc + off;
                break;
            }
            case 0xC7: { // ifnonnull
                int16_t off = readS16BE(code + frame.pc);
                frame.pc += 2;
                if (frame.popRef() != 0) frame.pc = opPc + off;
                break;
            }
            default:
                platform::logError("Unsupported opcode 0x%02X at %s.%s+%u",
                                   op, cls->name.c_str(), method->name.c_str(), opPc);
                return result;
        }
        continue;

    check_exc:
        if (hasPendingException()) {
            if (!handleExceptionInFrame(frame, opPc)) {
                return result;
            }
        }
    }

    return result;
}

} // namespace jvm
