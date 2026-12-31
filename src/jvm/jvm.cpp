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
    heapSlots_.reserve(4096);
    heapSlots_.push_back(nullptr); // Handle 0 = null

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

    std::string classPath = name + ".class";
    const auto* bytes = jar_.getEntry(classPath);
    if (!bytes) {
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
        invokeMethod(cls, it->second, nullptr, 0);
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
    for (ClassInfo* c = cls; c != nullptr; c = c->superClass) {
        auto it = c->staticFieldMap.find(key);
        if (it != c->staticFieldMap.end()) {
            ownerCls = c;
            slot = it->second;
            return true;
        }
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
    Handle id = 0;
    if (!freeHandles_.empty()) {
        id = freeHandles_.back();
        freeHandles_.pop_back();
        obj->id = id;
        obj->kind = kind;
        obj->cls = cls;
        heapSlots_[static_cast<size_t>(id)] = std::move(obj);
    } else {
        id = static_cast<Handle>(heapSlots_.size());
        obj->id = id;
        obj->kind = kind;
        obj->cls = cls;
        heapSlots_.push_back(std::move(obj));
    }
    liveObjectCount_++;
    return id;
}

Handle Jvm::allocObject(ClassInfo* cls) {
    if (!cls) cls = loadClass("java/lang/Object");
    ensureInitialized(cls);
    Handle h = allocRawObject(ObjectKind::Instance, cls);
    HeapObject* obj = getObject(h);
    obj->fields.assign(cls->instanceFieldCount, Slot::makeInt(0));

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
    if (!gcInProgress_ && liveObjectCount_ >= gcThreshold_) {
        collectGarbage();
        if (liveObjectCount_ >= gcThreshold_ / 2) {
            gcThreshold_ = liveObjectCount_ * 2 + 4096;
        }
    }
}

void Jvm::markHandle(Handle h) {
    if (h <= 0) return;
    std::vector<Handle> worklist;
    worklist.push_back(h);

    auto enqueue = [&](Handle child) {
        HeapObject* co = getObject(child);
        if (co && !co->marked) {
            worklist.push_back(child);
        }
    };

    while (!worklist.empty()) {
        Handle cur = worklist.back();
        worklist.pop_back();
        HeapObject* o = getObject(cur);
        if (!o || o->marked) continue;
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

    for (size_t i = 1; i < heapSlots_.size(); ++i) {
        if (heapSlots_[i]) heapSlots_[i]->marked = false;
    }

    for (const auto& kv : staticFields_) {
        for (const auto& s : kv.second) {
            if (s.kind == SlotKind::Ref) markHandle(s.asRef());
        }
    }

    for (const CallFrame* f : activeFrames_) {
        for (int32_t i = 0; i < f->localCount; ++i) {
            if (f->locals[i].kind == SlotKind::Ref) markHandle(f->locals[i].asRef());
        }
        for (int32_t i = 0; i < f->sp && i < f->stackCap; ++i) {
            if (f->stack[i].kind == SlotKind::Ref) markHandle(f->stack[i].asRef());
        }
    }

    for (Handle h : pinnedHandles_) markHandle(h);
    for (Handle h : tempRoots_) markHandle(h);
    for (Handle h : cpStringRoots_) markHandle(h);
    markHandle(pendingException_);

    for (size_t i = 1; i < heapSlots_.size(); ++i) {
        if (heapSlots_[i] && !heapSlots_[i]->marked) {
            heapSlots_[i].reset();
            freeHandles_.push_back(static_cast<Handle>(i));
            liveObjectCount_--;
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
    ResolvedCpEntry& cache = cls->cpCache[cpIdx];
    if (__builtin_expect(cache.kind == 2, 1)) {
        return cache.stringHandle;
    }
    const std::string& utf8 = cls->cpUtf8(cls->cp[cpIdx].index1);
    Handle h = allocStringUtf8(utf8);
    cache.kind = 2;
    cache.stringHandle = h;
    cpStringRoots_.push_back(h);
    return h;
}

ClassInfo* Jvm::resolveClassCp(ClassInfo* cls, uint16_t cpIdx) {
    ResolvedCpEntry& cache = cls->cpCache[cpIdx];
    if (__builtin_expect(cache.kind == 1, 1)) {
        return cache.targetCls;
    }
    ClassInfo* c = loadClass(cls->cpClassName(cpIdx));
    cache.kind = 1;
    cache.targetCls = c;
    return c;
}

ResolvedCpEntry& Jvm::resolveStaticFieldCp(ClassInfo* cls, uint16_t cpIdx) {
    ResolvedCpEntry& cache = cls->cpCache[cpIdx];
    if (__builtin_expect(cache.kind == 3, 1)) {
        return cache;
    }
    std::string fCls, fName, fDesc;
    cls->cpMemberRef(cpIdx, fCls, fName, fDesc);
    ClassInfo* targetCls = loadClass(fCls);
    ensureInitialized(targetCls);
    ClassInfo* owner = nullptr;
    int32_t slot = -1;
    cache.kind = 3;
    cache.targetCls = targetCls;
    cache.isWide = (fDesc == "J");
    if (findStaticField(targetCls, fName, fDesc, owner, slot)) {
        ensureInitialized(owner);
        cache.ownerCls = owner;
        cache.fieldSlot = slot;
    } else {
        NativeMethodFn* nf = findNative(targetCls, fCls, "$get_" + fName, fDesc);
        cache.resolvedNativePtr = reinterpret_cast<void*>(nf);
    }
    return cache;
}

ResolvedCpEntry& Jvm::resolveInstFieldCp(ClassInfo* cls, uint16_t cpIdx) {
    ResolvedCpEntry& cache = cls->cpCache[cpIdx];
    if (__builtin_expect(cache.kind == 4, 1)) {
        return cache;
    }
    std::string fCls, fName, fDesc;
    cls->cpMemberRef(cpIdx, fCls, fName, fDesc);
    ClassInfo* refCls = loadClass(fCls);
    cache.kind = 4;
    cache.targetCls = refCls;
    cache.isWide = (fDesc == "J");
    cache.fieldSlot = refCls ? findInstanceField(refCls, fName, fDesc) : -1;
    return cache;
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

NativeCallResult Jvm::invokeMethod(ClassInfo* cls, MethodInfo* method, const std::vector<Slot>& args) {
    return invokeMethod(cls, method, args.empty() ? nullptr : args.data(), static_cast<int>(args.size()));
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
        return invokeMethod(defCls, m, args.data(), static_cast<int>(args.size()));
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
        return invokeMethod(defCls, m, args.empty() ? nullptr : args.data(), static_cast<int>(args.size()));
    }
    NativeMethodFn* nf = findNative(cls, clsName, name, desc);
    if (nf) {
        return (*nf)(*this, args);
    }
    return {};
}

bool Jvm::dispatchInvoke(uint8_t op, CallFrame& frame, uint16_t cpIdx) {
    ResolvedCpEntry& cache = frame.cls->cpCache[cpIdx];
    if (__builtin_expect(cache.kind != 5, 0)) {
        frame.cls->cpMemberRef(cpIdx, cache.cachedClsName, cache.cachedName, cache.cachedDesc);
        cache.argSlots = countDescriptorArgSlots(cache.cachedDesc, cache.retVal, cache.retWide);
        cache.targetCls = loadClass(cache.cachedClsName);
        if (op == 0xB8) {
            ensureInitialized(cache.targetCls);
            ClassInfo* defCls = nullptr;
            MethodInfo* m = resolveMethod(cache.targetCls, cache.cachedName, cache.cachedDesc, defCls);
            if (m && !m->code.empty()) {
                cache.resolvedDefCls = defCls;
                cache.resolvedMethod = m;
            } else {
                cache.resolvedNativePtr = reinterpret_cast<void*>(findNative(cache.targetCls, cache.cachedClsName, cache.cachedName, cache.cachedDesc));
            }
        } else if (op == 0xB7) {
            ClassInfo* defCls = nullptr;
            MethodInfo* m = resolveMethod(cache.targetCls, cache.cachedName, cache.cachedDesc, defCls);
            if (m && !m->code.empty()) {
                cache.resolvedDefCls = defCls;
                cache.resolvedMethod = m;
            } else {
                cache.resolvedNativePtr = reinterpret_cast<void*>(findNative(cache.targetCls, cache.cachedClsName, cache.cachedName, cache.cachedDesc));
            }
        }
        cache.kind = 5;
    }

    const int totalSlots = cache.argSlots + (op == 0xB8 ? 0 : 1);
    Slot stackArgs[24];
    std::vector<Slot> heapArgs;
    Slot* argPtr = stackArgs;
    if (__builtin_expect(totalSlots > 24, 0)) {
        heapArgs.resize(static_cast<size_t>(totalSlots));
        argPtr = heapArgs.data();
    }
    for (int i = totalSlots - 1; i >= 0; --i) {
        argPtr[i] = frame.pop();
    }

    NativeCallResult res{};

    if (op == 0xB8) { // invokestatic (pre-resolved O(1))
        if (cache.resolvedMethod) {
            res = invokeMethod(cache.resolvedDefCls, cache.resolvedMethod, argPtr, totalSlots);
        } else if (cache.resolvedNativePtr) {
            std::vector<Slot> nargs(argPtr, argPtr + totalSlots);
            res = (*reinterpret_cast<NativeMethodFn*>(cache.resolvedNativePtr))(*this, nargs);
        } else {
            platform::logError("Unimplemented static method: %s.%s%s", cache.cachedClsName.c_str(), cache.cachedName.c_str(), cache.cachedDesc.c_str());
            return false;
        }
    } else if (op == 0xB7) { // invokespecial (pre-resolved O(1))
        if (__builtin_expect(argPtr[0].asRef() == 0, 0)) {
            throwException("java/lang/NullPointerException");
            return false;
        }
        if (cache.resolvedMethod) {
            res = invokeMethod(cache.resolvedDefCls, cache.resolvedMethod, argPtr, totalSlots);
        } else if (cache.resolvedNativePtr) {
            std::vector<Slot> nargs(argPtr, argPtr + totalSlots);
            res = (*reinterpret_cast<NativeMethodFn*>(cache.resolvedNativePtr))(*this, nargs);
        } else if (cache.cachedName == "<init>" && cache.cachedDesc == "()V") {
            // Empty native base constructor
        } else {
            platform::logError("Unimplemented special method: %s.%s%s", cache.cachedClsName.c_str(), cache.cachedName.c_str(), cache.cachedDesc.c_str());
            return false;
        }
    } else { // invokevirtual (0xB6) or invokeinterface (0xB9) with Monomorphic Inline Cache
        HeapObject* obj = getObject(argPtr[0].asRef());
        if (__builtin_expect(!obj, 0)) {
            throwException("java/lang/NullPointerException");
            return false;
        }
        ClassInfo* recvCls = obj->cls;
        if (__builtin_expect(cache.cachedReceiverCls == recvCls, 1)) {
            if (cache.resolvedMethod) {
                res = invokeMethod(cache.resolvedDefCls, cache.resolvedMethod, argPtr, totalSlots);
            } else if (cache.resolvedNativePtr) {
                std::vector<Slot> nargs(argPtr, argPtr + totalSlots);
                res = (*reinterpret_cast<NativeMethodFn*>(cache.resolvedNativePtr))(*this, nargs);
            }
        } else {
            ClassInfo* defCls = nullptr;
            MethodInfo* m = resolveMethod(recvCls, cache.cachedName, cache.cachedDesc, defCls);
            if (m && !m->code.empty()) {
                cache.cachedReceiverCls = recvCls;
                cache.resolvedDefCls = defCls;
                cache.resolvedMethod = m;
                cache.resolvedNativePtr = nullptr;
                res = invokeMethod(defCls, m, argPtr, totalSlots);
            } else {
                NativeMethodFn* nf = findNative(recvCls, cache.cachedClsName, cache.cachedName, cache.cachedDesc);
                if (nf) {
                    cache.cachedReceiverCls = recvCls;
                    cache.resolvedDefCls = nullptr;
                    cache.resolvedMethod = nullptr;
                    cache.resolvedNativePtr = reinterpret_cast<void*>(nf);
                    std::vector<Slot> nargs(argPtr, argPtr + totalSlots);
                    res = (*nf)(*this, nargs);
                } else {
                    platform::logError("Unimplemented virtual/iface method: %s.%s%s (runtime %s)",
                                       cache.cachedClsName.c_str(), cache.cachedName.c_str(), cache.cachedDesc.c_str(),
                                       recvCls ? recvCls->name.c_str() : "null");
                    return false;
                }
            }
        }
    }

    if (__builtin_expect(hasPendingException(), 0)) {
        return false;
    }

    if (cache.retVal) {
        if (cache.retWide) {
            frame.pushLong(res.ret.asLong());
        } else {
            frame.push(res.ret);
        }
    }
    return true;
}

NativeCallResult Jvm::invokeMethod(ClassInfo* cls, MethodInfo* method, const Slot* args, int argCount) {
    NativeCallResult result{};
    if (!cls || !method || method->code.empty()) return result;

    CallFrame frame;
    frame.init(cls, method, argCount);
    for (int i = 0; i < argCount; ++i) {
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
            case 0x00: break;
            case 0x01: frame.pushRef(0); break;
            case 0x02: frame.pushInt(-1); break;
            case 0x03: frame.pushInt(0); break;
            case 0x04: frame.pushInt(1); break;
            case 0x05: frame.pushInt(2); break;
            case 0x06: frame.pushInt(3); break;
            case 0x07: frame.pushInt(4); break;
            case 0x08: frame.pushInt(5); break;
            case 0x09: frame.pushLong(0); break;
            case 0x0A: frame.pushLong(1); break;

            case 0x10: {
                int8_t v = static_cast<int8_t>(code[frame.pc++]);
                frame.pushInt(static_cast<int32_t>(v));
                break;
            }
            case 0x11: {
                int16_t v = readS16BE(code + frame.pc);
                frame.pc += 2;
                frame.pushInt(static_cast<int32_t>(v));
                break;
            }
            case 0x12:
            case 0x13: {
                uint16_t idx = (op == 0x12) ? code[frame.pc++] : (frame.pc += 2, readU16BE(code + frame.pc - 2));
                const auto& e = cls->cp[idx];
                if (e.tag == 3 || e.tag == 4) frame.pushInt(e.intVal);
                else if (e.tag == 8) frame.pushRef(getCpString(cls, idx));
                else frame.pushRef(0);
                break;
            }
            case 0x14: {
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

            case 0x2E: {
                int32_t idx = frame.popInt();
                HeapObject* arr = getObject(frame.popRef());
                if (__builtin_expect(!arr || idx < 0 || static_cast<size_t>(idx) >= arr->intArr.size(), 0)) {
                    throwException(arr ? "java/lang/ArrayIndexOutOfBoundsException" : "java/lang/NullPointerException");
                    goto check_exc;
                }
                frame.pushInt(arr->intArr[idx]);
                break;
            }
            case 0x2F: {
                int32_t idx = frame.popInt();
                HeapObject* arr = getObject(frame.popRef());
                if (__builtin_expect(!arr || idx < 0 || static_cast<size_t>(idx) >= arr->longArr.size(), 0)) {
                    throwException(arr ? "java/lang/ArrayIndexOutOfBoundsException" : "java/lang/NullPointerException");
                    goto check_exc;
                }
                frame.pushLong(arr->longArr[idx]);
                break;
            }
            case 0x32: {
                int32_t idx = frame.popInt();
                HeapObject* arr = getObject(frame.popRef());
                if (__builtin_expect(!arr || idx < 0 || static_cast<size_t>(idx) >= arr->refArr.size(), 0)) {
                    throwException(arr ? "java/lang/ArrayIndexOutOfBoundsException" : "java/lang/NullPointerException");
                    goto check_exc;
                }
                frame.pushRef(arr->refArr[idx]);
                break;
            }
            case 0x33: {
                int32_t idx = frame.popInt();
                HeapObject* arr = getObject(frame.popRef());
                if (__builtin_expect(!arr || idx < 0 || static_cast<size_t>(idx) >= arr->byteArr.size(), 0)) {
                    throwException(arr ? "java/lang/ArrayIndexOutOfBoundsException" : "java/lang/NullPointerException");
                    goto check_exc;
                }
                frame.pushInt(static_cast<int32_t>(arr->byteArr[idx]));
                break;
            }
            case 0x34: {
                int32_t idx = frame.popInt();
                HeapObject* arr = getObject(frame.popRef());
                if (__builtin_expect(!arr || idx < 0 || static_cast<size_t>(idx) >= arr->charArr.size(), 0)) {
                    throwException(arr ? "java/lang/ArrayIndexOutOfBoundsException" : "java/lang/NullPointerException");
                    goto check_exc;
                }
                frame.pushInt(static_cast<int32_t>(arr->charArr[idx]));
                break;
            }
            case 0x35: {
                int32_t idx = frame.popInt();
                HeapObject* arr = getObject(frame.popRef());
                if (__builtin_expect(!arr || idx < 0 || static_cast<size_t>(idx) >= arr->shortArr.size(), 0)) {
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

            case 0x4F: {
                int32_t v = frame.popInt();
                int32_t idx = frame.popInt();
                HeapObject* arr = getObject(frame.popRef());
                if (__builtin_expect(!arr || idx < 0 || static_cast<size_t>(idx) >= arr->intArr.size(), 0)) {
                    throwException(arr ? "java/lang/ArrayIndexOutOfBoundsException" : "java/lang/NullPointerException");
                    goto check_exc;
                }
                arr->intArr[idx] = v;
                break;
            }
            case 0x50: {
                int64_t v = frame.popLong();
                int32_t idx = frame.popInt();
                HeapObject* arr = getObject(frame.popRef());
                if (__builtin_expect(!arr || idx < 0 || static_cast<size_t>(idx) >= arr->longArr.size(), 0)) {
                    throwException(arr ? "java/lang/ArrayIndexOutOfBoundsException" : "java/lang/NullPointerException");
                    goto check_exc;
                }
                arr->longArr[idx] = v;
                break;
            }
            case 0x53: {
                Handle v = frame.popRef();
                int32_t idx = frame.popInt();
                HeapObject* arr = getObject(frame.popRef());
                if (__builtin_expect(!arr || idx < 0 || static_cast<size_t>(idx) >= arr->refArr.size(), 0)) {
                    throwException(arr ? "java/lang/ArrayIndexOutOfBoundsException" : "java/lang/NullPointerException");
                    goto check_exc;
                }
                arr->refArr[idx] = v;
                break;
            }
            case 0x54: {
                int32_t v = frame.popInt();
                int32_t idx = frame.popInt();
                HeapObject* arr = getObject(frame.popRef());
                if (__builtin_expect(!arr || idx < 0 || static_cast<size_t>(idx) >= arr->byteArr.size(), 0)) {
                    throwException(arr ? "java/lang/ArrayIndexOutOfBoundsException" : "java/lang/NullPointerException");
                    goto check_exc;
                }
                arr->byteArr[idx] = static_cast<int8_t>(v);
                break;
            }
            case 0x55: {
                int32_t v = frame.popInt();
                int32_t idx = frame.popInt();
                HeapObject* arr = getObject(frame.popRef());
                if (__builtin_expect(!arr || idx < 0 || static_cast<size_t>(idx) >= arr->charArr.size(), 0)) {
                    throwException(arr ? "java/lang/ArrayIndexOutOfBoundsException" : "java/lang/NullPointerException");
                    goto check_exc;
                }
                arr->charArr[idx] = static_cast<uint16_t>(v);
                break;
            }
            case 0x56: {
                int32_t v = frame.popInt();
                int32_t idx = frame.popInt();
                HeapObject* arr = getObject(frame.popRef());
                if (__builtin_expect(!arr || idx < 0 || static_cast<size_t>(idx) >= arr->shortArr.size(), 0)) {
                    throwException(arr ? "java/lang/ArrayIndexOutOfBoundsException" : "java/lang/NullPointerException");
                    goto check_exc;
                }
                arr->shortArr[idx] = static_cast<int16_t>(v);
                break;
            }

            case 0x57: frame.sp -= 1; break;
            case 0x58: frame.sp -= 2; break;
            case 0x59: { Slot v = frame.stack[frame.sp - 1]; frame.push(v); break; }
            case 0x5A: {
                Slot v1 = frame.pop(), v2 = frame.pop();
                frame.push(v1); frame.push(v2); frame.push(v1);
                break;
            }
            case 0x5B: {
                Slot v1 = frame.pop(), v2 = frame.pop(), v3 = frame.pop();
                frame.push(v1); frame.push(v3); frame.push(v2); frame.push(v1);
                break;
            }
            case 0x5C: {
                Slot v1 = frame.stack[frame.sp - 1];
                Slot v2 = frame.stack[frame.sp - 2];
                frame.push(v2); frame.push(v1);
                break;
            }
            case 0x5D: {
                Slot v1 = frame.pop(), v2 = frame.pop(), v3 = frame.pop();
                frame.push(v2); frame.push(v1); frame.push(v3); frame.push(v2); frame.push(v1);
                break;
            }
            case 0x5E: {
                Slot v1 = frame.pop(), v2 = frame.pop(), v3 = frame.pop(), v4 = frame.pop();
                frame.push(v2); frame.push(v1); frame.push(v4); frame.push(v3); frame.push(v2); frame.push(v1);
                break;
            }
            case 0x5F: {
                Slot v1 = frame.pop(), v2 = frame.pop();
                frame.push(v1); frame.push(v2);
                break;
            }

            case 0x60: { int32_t b = frame.popInt(), a = frame.popInt(); frame.pushInt(static_cast<int32_t>(static_cast<uint32_t>(a) + static_cast<uint32_t>(b))); break; }
            case 0x61: { int64_t b = frame.popLong(), a = frame.popLong(); frame.pushLong(static_cast<int64_t>(static_cast<uint64_t>(a) + static_cast<uint64_t>(b))); break; }
            case 0x64: { int32_t b = frame.popInt(), a = frame.popInt(); frame.pushInt(static_cast<int32_t>(static_cast<uint32_t>(a) - static_cast<uint32_t>(b))); break; }
            case 0x65: { int64_t b = frame.popLong(), a = frame.popLong(); frame.pushLong(static_cast<int64_t>(static_cast<uint64_t>(a) - static_cast<uint64_t>(b))); break; }
            case 0x68: { int32_t b = frame.popInt(), a = frame.popInt(); frame.pushInt(static_cast<int32_t>(static_cast<uint32_t>(a) * static_cast<uint32_t>(b))); break; }
            case 0x69: { int64_t b = frame.popLong(), a = frame.popLong(); frame.pushLong(static_cast<int64_t>(static_cast<uint64_t>(a) * static_cast<uint64_t>(b))); break; }
            case 0x6C: {
                int32_t b = frame.popInt(), a = frame.popInt();
                if (__builtin_expect(b == 0, 0)) { throwException("java/lang/ArithmeticException"); goto check_exc; }
                frame.pushInt((a == INT32_MIN && b == -1) ? INT32_MIN : (a / b));
                break;
            }
            case 0x6D: {
                int64_t b = frame.popLong(), a = frame.popLong();
                if (__builtin_expect(b == 0, 0)) { throwException("java/lang/ArithmeticException"); goto check_exc; }
                frame.pushLong((a == INT64_MIN && b == -1) ? INT64_MIN : (a / b));
                break;
            }
            case 0x70: {
                int32_t b = frame.popInt(), a = frame.popInt();
                if (__builtin_expect(b == 0, 0)) { throwException("java/lang/ArithmeticException"); goto check_exc; }
                frame.pushInt((a == INT32_MIN && b == -1) ? 0 : (a % b));
                break;
            }
            case 0x71: {
                int64_t b = frame.popLong(), a = frame.popLong();
                if (__builtin_expect(b == 0, 0)) { throwException("java/lang/ArithmeticException"); goto check_exc; }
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

            case 0x84: {
                uint8_t idx = code[frame.pc++];
                int8_t inc = static_cast<int8_t>(code[frame.pc++]);
                frame.locals[idx] = Slot::makeInt(frame.locals[idx].asInt() + inc);
                break;
            }

            case 0x85: { int32_t v = frame.popInt(); frame.pushLong(static_cast<int64_t>(v)); break; }
            case 0x88: { int64_t v = frame.popLong(); frame.pushInt(static_cast<int32_t>(v)); break; }
            case 0x91: { int32_t v = frame.popInt(); frame.pushInt(static_cast<int32_t>(static_cast<int8_t>(v))); break; }
            case 0x92: { int32_t v = frame.popInt(); frame.pushInt(static_cast<int32_t>(static_cast<uint16_t>(v))); break; }
            case 0x93: { int32_t v = frame.popInt(); frame.pushInt(static_cast<int32_t>(static_cast<int16_t>(v))); break; }

            case 0x94: {
                int64_t b = frame.popLong(), a = frame.popLong();
                frame.pushInt((a > b) ? 1 : (a < b ? -1 : 0));
                break;
            }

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
            case 0xA7: { int16_t off = readS16BE(code + frame.pc); frame.pc = opPc + off; break; }
            case 0xC8: { int32_t off = readS32BE(code + frame.pc); frame.pc = opPc + off; break; }

            case 0xAA: {
                uint32_t pad = (4 - ((opPc + 1) & 3)) & 3;
                uint32_t p = opPc + 1 + pad;
                int32_t dflt = readS32BE(code + p);
                int32_t lo = readS32BE(code + p + 4);
                int32_t hi = readS32BE(code + p + 8);
                int32_t key = frame.popInt();
                if (key < lo || key > hi) frame.pc = opPc + dflt;
                else frame.pc = opPc + readS32BE(code + p + 12 + (key - lo) * 4);
                break;
            }
            case 0xAB: {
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

            case 0xAC: result.hasRet = true; result.ret = Slot::makeInt(frame.popInt()); return result;
            case 0xAD: result.hasRet = true; result.isWide = true; result.ret = Slot::makeLong(frame.popLong()); return result;
            case 0xB0: result.hasRet = true; result.ret = Slot::makeRef(frame.popRef()); return result;
            case 0xB1: return result;

            // Cached O(1) Field Access
            case 0xB2: { // getstatic
                uint16_t idx = readU16BE(code + frame.pc);
                frame.pc += 2;
                ResolvedCpEntry& rc = resolveStaticFieldCp(cls, idx);
                if (__builtin_expect(rc.ownerCls != nullptr, 1)) {
                    const Slot& val = staticFields_[rc.ownerCls][rc.fieldSlot];
                    if (rc.isWide) frame.pushLong(val.asLong());
                    else frame.push(val);
                } else if (rc.resolvedNativePtr) {
                    auto r = (*reinterpret_cast<NativeMethodFn*>(rc.resolvedNativePtr))(*this, {});
                    frame.push(r.ret);
                } else {
                    frame.pushRef(0);
                }
                break;
            }
            case 0xB3: { // putstatic
                uint16_t idx = readU16BE(code + frame.pc);
                frame.pc += 2;
                ResolvedCpEntry& rc = resolveStaticFieldCp(cls, idx);
                Slot val = rc.isWide ? Slot::makeLong(frame.popLong()) : frame.pop();
                if (__builtin_expect(rc.ownerCls != nullptr, 1)) {
                    staticFields_[rc.ownerCls][rc.fieldSlot] = val;
                }
                break;
            }
            case 0xB4: { // getfield
                uint16_t idx = readU16BE(code + frame.pc);
                frame.pc += 2;
                ResolvedCpEntry& rc = resolveInstFieldCp(cls, idx);
                HeapObject* obj = getObject(frame.popRef());
                if (__builtin_expect(!obj, 0)) { throwException("java/lang/NullPointerException"); goto check_exc; }
                int32_t slot = rc.fieldSlot;
                if (__builtin_expect(slot >= 0 && slot < static_cast<int32_t>(obj->fields.size()), 1)) {
                    if (rc.isWide) frame.pushLong(obj->fields[slot].asLong());
                    else frame.push(obj->fields[slot]);
                } else {
                    if (rc.isWide) frame.pushLong(0);
                    else frame.pushInt(0);
                }
                break;
            }
            case 0xB5: { // putfield
                uint16_t idx = readU16BE(code + frame.pc);
                frame.pc += 2;
                ResolvedCpEntry& rc = resolveInstFieldCp(cls, idx);
                Slot val = rc.isWide ? Slot::makeLong(frame.popLong()) : frame.pop();
                HeapObject* obj = getObject(frame.popRef());
                if (__builtin_expect(!obj, 0)) { throwException("java/lang/NullPointerException"); goto check_exc; }
                int32_t slot = rc.fieldSlot;
                if (__builtin_expect(slot >= 0 && slot < static_cast<int32_t>(obj->fields.size()), 1)) {
                    obj->fields[slot] = val;
                }
                break;
            }

            case 0xB6:
            case 0xB7:
            case 0xB8: {
                uint16_t idx = readU16BE(code + frame.pc);
                frame.pc += 2;
                if (__builtin_expect(!dispatchInvoke(op, frame, idx), 0)) goto check_exc;
                break;
            }
            case 0xB9: {
                uint16_t idx = readU16BE(code + frame.pc);
                frame.pc += 4;
                if (__builtin_expect(!dispatchInvoke(op, frame, idx), 0)) goto check_exc;
                break;
            }

            case 0xBB: {
                uint16_t idx = readU16BE(code + frame.pc);
                frame.pc += 2;
                frame.pushRef(allocObject(resolveClassCp(cls, idx)));
                break;
            }
            case 0xBC: {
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
            case 0xBD: {
                uint16_t idx = readU16BE(code + frame.pc);
                frame.pc += 2;
                int32_t count = frame.popInt();
                frame.pushRef(allocRefArray(cls->cpClassName(idx), count));
                break;
            }
            case 0xBE: {
                HeapObject* arr = getObject(frame.popRef());
                if (__builtin_expect(!arr, 0)) { throwException("java/lang/NullPointerException"); goto check_exc; }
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
            case 0xBF: {
                Handle exc = frame.popRef();
                pendingException_ = exc ? exc : allocObjectByName("java/lang/NullPointerException");
                goto check_exc;
            }
            case 0xC0: {
                uint16_t idx = readU16BE(code + frame.pc);
                frame.pc += 2;
                Handle h = frame.stack[frame.sp - 1].asRef();
                if (h != 0 && !isInstanceOf(h, cls->cpClassName(idx))) {
                    throwException("java/lang/ClassCastException");
                    goto check_exc;
                }
                break;
            }
            case 0xC1: {
                uint16_t idx = readU16BE(code + frame.pc);
                frame.pc += 2;
                Handle h = frame.popRef();
                frame.pushInt((h != 0 && isInstanceOf(h, cls->cpClassName(idx))) ? 1 : 0);
                break;
            }
            case 0xC2:
            case 0xC3: {
                (void)frame.popRef();
                break;
            }
            case 0xC4: {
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
            case 0xC5: {
                uint16_t idx = readU16BE(code + frame.pc);
                uint8_t dimsCount = code[frame.pc + 2];
                frame.pc += 3;
                std::vector<int32_t> dims(dimsCount);
                for (int i = dimsCount - 1; i >= 0; --i) dims[i] = frame.popInt();
                frame.pushRef(allocMultiArray(cls->cpClassName(idx), dims, 0));
                break;
            }
            case 0xC6: {
                int16_t off = readS16BE(code + frame.pc);
                frame.pc += 2;
                if (frame.popRef() == 0) frame.pc = opPc + off;
                break;
            }
            case 0xC7: {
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
