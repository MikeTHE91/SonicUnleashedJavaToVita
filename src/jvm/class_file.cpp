#include "class_file.hpp"
#include "../platform/platform.hpp"

#include <cstring>

namespace jvm {

namespace {

class ByteReader {
public:
    ByteReader(const uint8_t* data, size_t size) : data_(data), size_(size), pos_(0) {}

    bool canRead(size_t n) const { return pos_ + n <= size_; }
    size_t pos() const { return pos_; }

    uint8_t u1() {
        if (!canRead(1)) return 0;
        return data_[pos_++];
    }

    uint16_t u2() {
        if (!canRead(2)) return 0;
        uint16_t v = static_cast<uint16_t>((data_[pos_] << 8) | data_[pos_ + 1]);
        pos_ += 2;
        return v;
    }

    uint32_t u4() {
        if (!canRead(4)) return 0;
        uint32_t v = (static_cast<uint32_t>(data_[pos_]) << 24) |
                     (static_cast<uint32_t>(data_[pos_ + 1]) << 16) |
                     (static_cast<uint32_t>(data_[pos_ + 2]) << 8) |
                     static_cast<uint32_t>(data_[pos_ + 3]);
        pos_ += 4;
        return v;
    }

    uint64_t u8() {
        uint64_t hi = u4();
        uint64_t lo = u4();
        return (hi << 32) | lo;
    }

    void skip(size_t n) {
        pos_ = (pos_ + n <= size_) ? (pos_ + n) : size_;
    }

    std::string bytes(size_t n) {
        if (!canRead(n)) n = size_ - pos_;
        std::string s(reinterpret_cast<const char*>(data_ + pos_), n);
        pos_ += n;
        return s;
    }

    const uint8_t* ptr() const { return data_ + pos_; }

private:
    const uint8_t* data_;
    size_t size_;
    size_t pos_;
};

const std::string kEmptyStr;

} // namespace

const std::string& ClassInfo::cpUtf8(uint16_t idx) const {
    if (idx < cp.size() && cp[idx].tag == 1) {
        return cp[idx].utf8;
    }
    return kEmptyStr;
}

const std::string& ClassInfo::cpClassName(uint16_t idx) const {
    if (idx < cp.size() && cp[idx].tag == 7) {
        return cpUtf8(cp[idx].index1);
    }
    return kEmptyStr;
}

void ClassInfo::cpMemberRef(uint16_t idx, std::string& cls, std::string& name, std::string& desc) const {
    if (idx >= cp.size()) return;
    const auto& e = cp[idx];
    if (e.tag != 9 && e.tag != 10 && e.tag != 11) return;
    cls = cpClassName(e.index1);
    if (e.index2 < cp.size() && cp[e.index2].tag == 12) {
        name = cpUtf8(cp[e.index2].index1);
        desc = cpUtf8(cp[e.index2].index2);
    }
}

int countDescriptorArgSlots(const std::string& desc, bool& returnsValue, bool& returnsWide) {
    int slots = 0;
    size_t i = 0;
    if (i < desc.size() && desc[i] == '(') ++i;
    while (i < desc.size() && desc[i] != ')') {
        char c = desc[i];
        if (c == 'J' || c == 'D') {
            slots += 2;
            ++i;
        } else if (c == 'L') {
            slots += 1;
            while (i < desc.size() && desc[i] != ';') ++i;
            if (i < desc.size()) ++i;
        } else if (c == '[') {
            slots += 1;
            while (i < desc.size() && desc[i] == '[') ++i;
            if (i < desc.size() && desc[i] == 'L') {
                while (i < desc.size() && desc[i] != ';') ++i;
            }
            if (i < desc.size()) ++i;
        } else {
            slots += 1;
            ++i;
        }
    }
    returnsValue = false;
    returnsWide = false;
    if (i < desc.size() && desc[i] == ')') {
        ++i;
        if (i < desc.size() && desc[i] != 'V') {
            returnsValue = true;
            returnsWide = (desc[i] == 'J' || desc[i] == 'D');
        }
    }
    return slots;
}

bool parseClassFile(const uint8_t* data, size_t size, ClassInfo& out) {
    ByteReader r(data, size);
    uint32_t magic = r.u4();
    if (magic != 0xCAFEBABEu) {
        platform::logError("Invalid class magic: 0x%08X", magic);
        return false;
    }

    (void)r.u2(); // minor
    (void)r.u2(); // major

    uint16_t cpCount = r.u2();
    out.cp.assign(cpCount, ConstantPoolEntry{});
    out.cpCache.assign(cpCount, ResolvedCpEntry{});

    for (uint16_t i = 1; i < cpCount; ++i) {
        uint8_t tag = r.u1();
        out.cp[i].tag = tag;
        switch (tag) {
            case 1: { // Utf8
                uint16_t len = r.u2();
                out.cp[i].utf8 = r.bytes(len);
                break;
            }
            case 3: // Integer
            case 4: // Float
                out.cp[i].intVal = static_cast<int32_t>(r.u4());
                break;
            case 5: // Long
            case 6: // Double
                out.cp[i].longVal = static_cast<int64_t>(r.u8());
                ++i; // takes two CP slots
                break;
            case 7: // Class
            case 8: // String
                out.cp[i].index1 = r.u2();
                break;
            case 9:  // Fieldref
            case 10: // Methodref
            case 11: // InterfaceMethodref
            case 12: // NameAndType
                out.cp[i].index1 = r.u2();
                out.cp[i].index2 = r.u2();
                break;
            default:
                platform::logError("Unsupported CP tag %u at index %u", tag, i);
                return false;
        }
    }

    out.accessFlags = r.u2();
    uint16_t thisIdx = r.u2();
    uint16_t superIdx = r.u2();
    out.name = out.cpClassName(thisIdx);
    out.superName = (superIdx != 0) ? out.cpClassName(superIdx) : "";

    uint16_t ifaceCount = r.u2();
    out.interfaces.reserve(ifaceCount);
    for (uint16_t i = 0; i < ifaceCount; ++i) {
        out.interfaces.push_back(out.cpClassName(r.u2()));
    }

    uint16_t fieldCount = r.u2();
    out.fields.reserve(fieldCount);
    for (uint16_t i = 0; i < fieldCount; ++i) {
        FieldInfo f;
        f.accessFlags = r.u2();
        f.name = out.cpUtf8(r.u2());
        f.descriptor = out.cpUtf8(r.u2());
        uint16_t attrCount = r.u2();
        for (uint16_t a = 0; a < attrCount; ++a) {
            (void)r.u2();
            uint32_t alen = r.u4();
            r.skip(alen);
        }
        out.fields.push_back(std::move(f));
    }

    uint16_t methodCount = r.u2();
    out.methods.reserve(methodCount);
    for (uint16_t i = 0; i < methodCount; ++i) {
        MethodInfo m;
        m.accessFlags = r.u2();
        m.name = out.cpUtf8(r.u2());
        m.descriptor = out.cpUtf8(r.u2());
        m.argSlots = countDescriptorArgSlots(m.descriptor, m.returnsValue, m.returnsWide);

        uint16_t attrCount = r.u2();
        for (uint16_t a = 0; a < attrCount; ++a) {
            std::string attrName = out.cpUtf8(r.u2());
            uint32_t alen = r.u4();
            size_t attrStart = r.pos();
            if (attrName == "Code") {
                m.maxStack = r.u2();
                m.maxLocals = r.u2();
                uint32_t codeLen = r.u4();
                m.code.resize(codeLen);
                if (codeLen > 0 && r.canRead(codeLen)) {
                    std::memcpy(m.code.data(), r.ptr(), codeLen);
                    r.skip(codeLen);
                }
                uint16_t excLen = r.u2();
                m.exceptionTable.reserve(excLen);
                for (uint16_t e = 0; e < excLen; ++e) {
                    ExceptionHandler h;
                    h.startPc = r.u2();
                    h.endPc = r.u2();
                    h.handlerPc = r.u2();
                    h.catchTypeIdx = r.u2();
                    if (h.catchTypeIdx != 0) {
                        h.catchTypeName = out.cpClassName(h.catchTypeIdx);
                    }
                    m.exceptionTable.push_back(std::move(h));
                }
            }
            size_t consumed = r.pos() - attrStart;
            if (consumed < alen) r.skip(alen - consumed);
        }
        out.methods.push_back(std::move(m));
    }

    // Build method lookup map
    for (auto& m : out.methods) {
        out.methodMap[m.name + ":" + m.descriptor] = &m;
    }

    return true;
}

} // namespace jvm
