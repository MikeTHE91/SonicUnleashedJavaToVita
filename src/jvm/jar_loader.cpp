#include "jar_loader.hpp"
#include "../platform/platform.hpp"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>

namespace jvm {

namespace {

uint16_t readU16LE(const uint8_t* p) {
    return static_cast<uint16_t>(p[0] | (p[1] << 8));
}

uint32_t readU32LE(const uint8_t* p) {
    return static_cast<uint32_t>(p[0] | (p[1] << 8) | (p[2] << 16) | (p[3] << 24));
}

// Self-contained RFC 1951 raw DEFLATE inflater (zero external dependencies)
struct BitStream {
    const uint8_t* data;
    size_t size;
    size_t bytePos = 0;
    uint32_t bitBuf = 0;
    int bitCount = 0;

    uint32_t readBits(int n) {
        while (bitCount < n) {
            uint8_t b = (bytePos < size) ? data[bytePos++] : 0;
            bitBuf |= static_cast<uint32_t>(b) << bitCount;
            bitCount += 8;
        }
        uint32_t val = bitBuf & ((1u << n) - 1u);
        bitBuf >>= n;
        bitCount -= n;
        return val;
    }

    void alignToByte() {
        bitBuf = 0;
        bitCount = 0;
    }

    uint8_t readAlignedByte() {
        return (bytePos < size) ? data[bytePos++] : 0;
    }
};

struct HuffmanTree {
    static constexpr int kMaxBits = 15;
    std::array<int, kMaxBits + 1> count{};
    std::vector<int> symbols;

    bool build(const uint8_t* lengths, int numSyms) {
        count.fill(0);
        for (int i = 0; i < numSyms; ++i) {
            if (lengths[i] > kMaxBits) return false;
            count[lengths[i]]++;
        }
        if (count[0] == numSyms) {
            symbols.clear();
            return true;
        }
        std::array<int, kMaxBits + 1> offs{};
        int sum = 0;
        for (int bits = 1; bits <= kMaxBits; ++bits) {
            offs[bits] = sum;
            sum += count[bits];
        }
        symbols.assign(static_cast<size_t>(sum), 0);
        for (int i = 0; i < numSyms; ++i) {
            if (lengths[i] != 0) {
                symbols[offs[lengths[i]]++] = i;
            }
        }
        return true;
    }

    int decode(BitStream& bs) const {
        int code = 0;
        int first = 0;
        int index = 0;
        for (int len = 1; len <= kMaxBits; ++len) {
            code |= static_cast<int>(bs.readBits(1));
            int c = count[len];
            if (code - c < first) {
                return symbols[static_cast<size_t>(index + (code - first))];
            }
            index += c;
            first = (first + c) << 1;
            code <<= 1;
        }
        return -1;
    }
};

bool inflateRaw(const uint8_t* src, size_t srcLen, std::vector<uint8_t>& out, size_t expectedSize) {
    out.clear();
    out.reserve(expectedSize);

    static constexpr uint16_t kLenBase[29] = {
        3,4,5,6,7,8,9,10,11,13,15,17,19,23,27,31,35,43,51,59,67,83,99,115,131,163,195,227,258
    };
    static constexpr uint8_t kLenExtra[29] = {
        0,0,0,0,0,0,0,0,1,1,1,1,2,2,2,2,3,3,3,3,4,4,4,4,5,5,5,5,0
    };
    static constexpr uint16_t kDistBase[30] = {
        1,2,3,4,5,7,9,13,17,25,33,49,65,97,129,193,257,385,513,769,
        1025,1537,2049,3073,4097,6145,8193,12289,16385,24577
    };
    static constexpr uint8_t kDistExtra[30] = {
        0,0,0,0,1,1,2,2,3,3,4,4,5,5,6,6,7,7,8,8,9,9,10,10,11,11,12,12,13,13
    };
    static constexpr uint8_t kCodeLenOrder[19] = {
        16,17,18,0,8,7,9,6,10,5,11,4,12,3,13,2,14,1,15
    };

    BitStream bs{src, srcLen};
    bool isFinal = false;

    while (!isFinal) {
        isFinal = (bs.readBits(1) != 0);
        uint32_t btype = bs.readBits(2);

        if (btype == 0) {
            // Stored (uncompressed) block
            bs.alignToByte();
            uint16_t len = static_cast<uint16_t>(bs.readAlignedByte() | (bs.readAlignedByte() << 8));
            (void)bs.readAlignedByte();
            (void)bs.readAlignedByte();
            for (uint16_t i = 0; i < len; ++i) {
                out.push_back(bs.readAlignedByte());
            }
        } else if (btype == 1 || btype == 2) {
            HuffmanTree litTree;
            HuffmanTree distTree;

            if (btype == 1) {
                uint8_t litLens[288];
                for (int i = 0; i <= 143; ++i) litLens[i] = 8;
                for (int i = 144; i <= 255; ++i) litLens[i] = 9;
                for (int i = 256; i <= 279; ++i) litLens[i] = 7;
                for (int i = 280; i <= 287; ++i) litLens[i] = 8;
                uint8_t distLens[32];
                for (int i = 0; i < 32; ++i) distLens[i] = 5;
                litTree.build(litLens, 288);
                distTree.build(distLens, 32);
            } else {
                int hlit = static_cast<int>(bs.readBits(5)) + 257;
                int hdist = static_cast<int>(bs.readBits(5)) + 1;
                int hclen = static_cast<int>(bs.readBits(4)) + 4;

                uint8_t clLens[19]{};
                for (int i = 0; i < hclen; ++i) {
                    clLens[kCodeLenOrder[i]] = static_cast<uint8_t>(bs.readBits(3));
                }
                HuffmanTree clTree;
                if (!clTree.build(clLens, 19)) return false;

                std::vector<uint8_t> lens(static_cast<size_t>(hlit + hdist), 0);
                int idx = 0;
                while (idx < hlit + hdist) {
                    int sym = clTree.decode(bs);
                    if (sym < 0) return false;
                    if (sym < 16) {
                        lens[static_cast<size_t>(idx++)] = static_cast<uint8_t>(sym);
                    } else if (sym == 16) {
                        if (idx == 0) return false;
                        int rep = static_cast<int>(bs.readBits(2)) + 3;
                        uint8_t prev = lens[static_cast<size_t>(idx - 1)];
                        while (rep-- > 0 && idx < hlit + hdist) lens[static_cast<size_t>(idx++)] = prev;
                    } else if (sym == 17) {
                        int rep = static_cast<int>(bs.readBits(3)) + 3;
                        while (rep-- > 0 && idx < hlit + hdist) lens[static_cast<size_t>(idx++)] = 0;
                    } else if (sym == 18) {
                        int rep = static_cast<int>(bs.readBits(7)) + 11;
                        while (rep-- > 0 && idx < hlit + hdist) lens[static_cast<size_t>(idx++)] = 0;
                    } else {
                        return false;
                    }
                }
                if (!litTree.build(lens.data(), hlit)) return false;
                if (!distTree.build(lens.data() + hlit, hdist)) return false;
            }

            while (true) {
                int sym = litTree.decode(bs);
                if (sym < 0) return false;
                if (sym < 256) {
                    out.push_back(static_cast<uint8_t>(sym));
                } else if (sym == 256) {
                    break;
                } else {
                    int lenIdx = sym - 257;
                    if (lenIdx < 0 || lenIdx >= 29) return false;
                    int length = kLenBase[lenIdx] + static_cast<int>(bs.readBits(kLenExtra[lenIdx]));
                    int distSym = distTree.decode(bs);
                    if (distSym < 0 || distSym >= 30) return false;
                    int dist = kDistBase[distSym] + static_cast<int>(bs.readBits(kDistExtra[distSym]));
                    if (dist <= 0 || static_cast<size_t>(dist) > out.size()) return false;
                    for (int k = 0; k < length; ++k) {
                        uint8_t b = out[out.size() - static_cast<size_t>(dist)];
                        out.push_back(b);
                    }
                }
            }
        } else {
            return false;
        }
    }

    return true;
}

} // namespace

std::string JarLoader::normalizeName(const std::string& name) {
    std::string out = name;
    while (!out.empty() && out[0] == '/') {
        out.erase(out.begin());
    }
    return out;
}

bool JarLoader::loadFromFile(const std::string& path) {
    FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) {
        platform::logError("Failed to open JAR: %s", path.c_str());
        return false;
    }
    std::fseek(f, 0, SEEK_END);
    long sz = std::ftell(f);
    std::fseek(f, 0, SEEK_SET);
    if (sz <= 0) {
        std::fclose(f);
        return false;
    }
    std::vector<uint8_t> buf(static_cast<size_t>(sz));
    size_t n = std::fread(buf.data(), 1, buf.size(), f);
    std::fclose(f);
    if (n != buf.size()) {
        return false;
    }
    return loadFromMemory(buf.data(), buf.size());
}

bool JarLoader::loadFromMemory(const uint8_t* data, size_t size) {
    entries_.clear();
    manifest_.clear();

    if (size < 22) return false;

    size_t eocdPos = size;
    size_t minPos = (size > 65557) ? (size - 65557) : 0;
    for (size_t i = size - 22; ; --i) {
        if (readU32LE(data + i) == 0x06054b50u) {
            eocdPos = i;
            break;
        }
        if (i == minPos) break;
    }
    if (eocdPos == size) {
        platform::logError("Invalid JAR/ZIP: EOCD not found");
        return false;
    }

    uint16_t totalEntries = readU16LE(data + eocdPos + 10);
    uint32_t cdOffset = readU32LE(data + eocdPos + 16);

    size_t pos = cdOffset;
    for (uint16_t idx = 0; idx < totalEntries; ++idx) {
        if (pos + 46 > size) return false;
        if (readU32LE(data + pos) != 0x02014b50u) return false;

        uint16_t method = readU16LE(data + pos + 10);
        uint32_t compSize = readU32LE(data + pos + 20);
        uint32_t uncompSize = readU32LE(data + pos + 24);
        uint16_t nameLen = readU16LE(data + pos + 28);
        uint16_t extraLen = readU16LE(data + pos + 30);
        uint16_t commentLen = readU16LE(data + pos + 32);
        uint32_t localHeaderOffset = readU32LE(data + pos + 42);

        if (pos + 46 + nameLen > size) return false;
        std::string name(reinterpret_cast<const char*>(data + pos + 46), nameLen);
        pos += 46 + nameLen + extraLen + commentLen;

        if (!name.empty() && name.back() == '/') continue;

        if (localHeaderOffset + 30 > size) return false;
        if (readU32LE(data + localHeaderOffset) != 0x04034b50u) return false;

        uint16_t localNameLen = readU16LE(data + localHeaderOffset + 26);
        uint16_t localExtraLen = readU16LE(data + localHeaderOffset + 28);
        size_t dataStart = localHeaderOffset + 30 + localNameLen + localExtraLen;
        if (dataStart + compSize > size) return false;

        std::vector<uint8_t> out;
        if (method == 0) {
            if (compSize != uncompSize) return false;
            out.assign(data + dataStart, data + dataStart + uncompSize);
        } else if (method == 8) {
            if (!inflateRaw(data + dataStart, compSize, out, uncompSize)) {
                platform::logError("inflateRaw failed for %s", name.c_str());
                return false;
            }
        } else {
            platform::logError("Unsupported ZIP compression method %u for %s", method, name.c_str());
            return false;
        }

        entries_[normalizeName(name)] = std::move(out);
    }

    parseManifest();
    platform::logInfo("Loaded JAR with %zu entries", entries_.size());
    return true;
}

void JarLoader::parseManifest() {
    auto it = entries_.find("META-INF/MANIFEST.MF");
    if (it == entries_.end()) return;

    std::string text(reinterpret_cast<const char*>(it->second.data()), it->second.size());
    std::string curKey;
    size_t start = 0;
    while (start < text.size()) {
        size_t end = text.find('\n', start);
        if (end == std::string::npos) end = text.size();
        std::string line = text.substr(start, end - start);
        if (!line.empty() && line.back() == '\r') line.pop_back();
        start = end + 1;

        if (line.empty()) {
            curKey.clear();
            continue;
        }
        if (line[0] == ' ' && !curKey.empty()) {
            manifest_[curKey] += line.substr(1);
            continue;
        }
        size_t colon = line.find(':');
        if (colon != std::string::npos) {
            std::string key = line.substr(0, colon);
            std::string val = line.substr(colon + 1);
            while (!val.empty() && val.front() == ' ') val.erase(val.begin());
            while (!val.empty() && val.back() == ' ') val.pop_back();
            manifest_[key] = val;
            curKey = key;
        }
    }
}

bool JarLoader::hasEntry(const std::string& name) const {
    return entries_.find(normalizeName(name)) != entries_.end();
}

const std::vector<uint8_t>* JarLoader::getEntry(const std::string& name) const {
    auto it = entries_.find(normalizeName(name));
    if (it == entries_.end()) return nullptr;
    return &it->second;
}

std::string JarLoader::getManifestProperty(const std::string& key) const {
    auto it = manifest_.find(key);
    if (it == manifest_.end()) return "";
    return it->second;
}

std::vector<std::string> JarLoader::listEntries() const {
    std::vector<std::string> names;
    names.reserve(entries_.size());
    for (const auto& kv : entries_) {
        names.push_back(kv.first);
    }
    std::sort(names.begin(), names.end());
    return names;
}

} // namespace jvm
