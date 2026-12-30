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
    int32_t slot = -1; // instance slot or static slot
    bool isStatic() const { return (accessFlags & 0x0008) != 0; }
    bool isWide() const { return descriptor == "J" || descriptor == "D"; }
};

struct ExceptionHandler {
    uint16_t startPc = 0;
    uint16_t endPc = 0;
    uint16_t handlerPc = 0;
    uint16_t catchTypeIdx = 0;
    std::string catchTypeName; // empty means catch-all
};

struct MethodInfo {
    uint16_t accessFlags = 0;
    std::string name;
    std::string descriptor;
    uint16_t maxStack = 0;
    uint16_t maxLocals = 0;
    std::vector<uint8_t> code;
    std::vector<ExceptionHandler> exceptionTable;
    int argSlots = 0;     // excluding 'this'
    bool returnsValue = false;
    bool returnsWide = false;

    bool isStatic() const { return (accessFlags & 0x0008) != 0; }
    bool isNative() const { return (accessFlags & 0x0100) != 0; }
    bool isAbstract() const { return (accessFlags & 0x0400) != 0; }
};

struct ClassInfo {
    std::string name;
    std::string superName;
    std::vector<std::string> interfaces;
    uint16_t accessFlags = 0;

    std::vector<ConstantPoolEntry> cp;
    std::vector<FieldInfo> fields;
    std::vector<MethodInfo> methods;

    // Resolved runtime metadata
    ClassInfo* superClass = nullptr;
    int32_t instanceFieldCount = 0;
    int32_t staticFieldCount = 0;
    bool initialized = false;
    bool isNativeStub = false;

    std::unordered_map<std::string, int32_t> instanceFieldMap; // "name:desc" -> slot
    std::unordered_map<std::string, int32_t> staticFieldMap;   // "name:desc" -> slot
    std::unordered_map<std::string, MethodInfo*> methodMap;    // "name:desc" -> MethodInfo*

    // Helper accessors for constant pool
    const std::string& cpUtf8(uint16_t idx) const;
    const std::string& cpClassName(uint16_t idx) const;
    void cpMemberRef(uint16_t idx, std::string& cls, std::string& name, std::string& desc) const;
};

bool parseClassFile(const uint8_t* data, size_t size, ClassInfo& out);
int countDescriptorArgSlots(const std::string& desc, bool& returnsValue, bool& returnsWide);

} // namespace jvm
