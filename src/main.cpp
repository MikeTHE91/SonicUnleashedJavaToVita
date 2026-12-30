#include "j2me/midp_runtime.hpp"
#include "jvm/jar_loader.hpp"
#include "jvm/jvm.hpp"
#include "platform/platform.hpp"

int main(int /*argc*/, char* /*argv*/[]) {
    if (!platform::init()) {
        platform::logError("Platform initialization failed");
        return 1;
    }

    jvm::JarLoader jar;
    std::string jarPath = platform::getJarPath();
    if (!jar.loadFromFile(jarPath)) {
        platform::logError("Could not load JAR from %s", jarPath.c_str());
        platform::shutdown();
        return 1;
    }

    jvm::Jvm vm(jar);
    j2me::MidpRuntime runtime(vm);
    runtime.registerAllNatives();

    // Parse MIDlet-1 main class from manifest (defaults to GloftSOUN)
    std::string mainClass = "GloftSOUN";
    std::string midlet1 = jar.getManifestProperty("MIDlet-1");
    if (!midlet1.empty()) {
        size_t lastComma = midlet1.rfind(',');
        if (lastComma != std::string::npos) {
            std::string cls = midlet1.substr(lastComma + 1);
            while (!cls.empty() && cls.front() == ' ') cls.erase(cls.begin());
            while (!cls.empty() && cls.back() == ' ') cls.pop_back();
            if (!cls.empty()) mainClass = cls;
        }
    }

    platform::logInfo("Starting Sonic Unleashed MIDlet (%s)...", mainClass.c_str());
    runtime.startMidlet(mainClass);

    platform::shutdown();
    return 0;
}
