#pragma once

#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace jvm {

class JarLoader {
public:
    bool loadFromFile(const std::string& path);
    bool loadFromMemory(const uint8_t* data, size_t size);

    bool hasEntry(const std::string& name) const;
    const std::vector<uint8_t>* getEntry(const std::string& name) const;
    std::string getManifestProperty(const std::string& key) const;
    std::vector<std::string> listEntries() const;

private:
    std::unordered_map<std::string, std::vector<uint8_t>> entries_;
    std::unordered_map<std::string, std::string> manifest_;

    void parseManifest();
    static std::string normalizeName(const std::string& name);
};

} // namespace jvm
