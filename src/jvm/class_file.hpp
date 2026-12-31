#pragma once

#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace jvm {

struct ConstantPoolEntry {
    uint8_t tag = 0;
    int32_t intVal = 0;
    int64_t longVal = 0;
    uint16_t index1 = 0;
    uint16_t index2 = 0;
    std::string utf8;
};

struct FieldInfo {
    uint16_t accessFlags = 0;
    std::string name;
    std::string descriptor;
    int32_t slot = -1;
    bool isStatic() const { return (accessFlags & 0x0008) != 0; }
    bool isWide() const { return descriptor == "J" || descriptor == "D"; }
};

struct ExceptionHandler {
    uint16_t startPc = 0;
    uint16_t endPc = 0;
    uint16_t handlerPc = 0;
    uint16_t catchTypeIdx = 0;
    std::string catchTypeName;
};

struct MethodInfo {
    uint16_t accessFlags = 0;
    std::string name;
    std::string descriptor;
    uint16_t maxStack = 0;
    uint16_t maxLocals = 0;
    std::vector<uint8_t> code;
    std::vector<ExceptionHandler> exceptionTable;
    int argSlots = 0;
    bool returnsValue = false;
    bool returnsWide = false;

    bool isStatic() const { return (accessFlags & 0x0008) != 0; }
    bool isNative() const { return (accessFlags & 0x0100) != 0; }
    bool isAbstract() const { return (accessFlags & 0x0400) != 0; }
};

struct ClassInfo;

// Pre-resolved constant pool cache entry for O(1) zero-allocation bytecode execution
struct ResolvedCpEntry {
    uint8_t kind = 0; // 0=unresolved, 1=class, 2=string, 3=staticField, 4=instField, 5=method
    ClassInfo* targetCls = nullptr;
    ClassInfo* ownerCls = nullptr;
    int32_t fieldSlot = -1;
    int32_t stringHandle = 0;
    bool isWide = false;

    // Method dispatch cache (monomorphic inline cache for virtual/interface calls)
    int argSlots = 0;
    bool retVal = false;
    bool retWide = false;
    std::string cachedName;
    std::string cachedDesc;
    std::string cachedClsName;

    // Fast-path cached resolution
    ClassInfo* cachedReceiverCls = nullptr;
    ClassInfo* resolvedDefCls = nullptr;
    MethodInfo* resolvedMethod = nullptr;
    void* resolvedNativePtr = nullptr; // NativeMethodFn*
};

struct ClassInfo {
    std::string name;
    std::string superName;
    std::vector<std::string> interfaces;
    uint16_t accessFlags = 0;

    std::vector<ConstantPoolEntry> cp;
    std::vector<ResolvedCpEntry> cpCache;
    std::vector<FieldInfo> fields;
    std::vector<MethodInfo> methods;

    ClassInfo* superClass = nullptr;
    int32_t instanceFieldCount = 0;
    int32_t staticFieldCount = 0;
    bool initialized = false;
    bool isNativeStub = false;

    std::unordered_map<std::string, int32_t> instanceFieldMap;
    std::unordered_map<std::string, int32_t> staticFieldMap;
    std::unordered_map<std::string, MethodInfo*> methodMap;

    const std::string& cpUtf8(uint16_t idx) const;
    const std::string& cpClassName(uint16_t idx) const;
    void cpMemberRef(uint16_t idx, std::string& cls, std::string& name, std::string& desc) const;
};

bool parseClassFile(const uint8_t* data, size_t size, ClassInfo& out);
int countDescriptorArgSlots(const std::string& desc, bool& returnsValue, bool& returnsWide);

} // namespace jvm
