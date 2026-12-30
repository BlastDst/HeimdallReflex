#include "../../src/core/config_store.hpp"

#include <fstream>
#include <iostream>
#include <stdexcept>

namespace {

void expect(bool value, const char* message) {
    if (!value) throw std::runtime_error(message);
}

} // namespace

int main(int argc, char* argv[]) {
    expect(argc == 2, "Pass a scratch path for the config file");
    const std::filesystem::path path(argv[1]);
    std::filesystem::remove(path);
    const heimdall::ConfigStore store(path);
    const auto defaults = store.load();
    expect(defaults.mode == heimdall::ParryMode::AutoPerfectParry, "Automatic mode defaults on");
    expect(defaults.omniDirectional && defaults.soundFeedback, "Direction and sound defaults");
    expect(defaults.hotkeyVk == 0x78 && defaults.hotkeyMods == 0, "Default unmodified F9");
    expect(!std::filesystem::exists(path), "Loading defaults leaves the disk alone");

    heimdall::UserConfig options;
    options.mode = heimdall::ParryMode::AlwaysPerfectOnBlock;
    options.omniDirectional = false;
    options.soundFeedback = false;
    options.hotkeyVk = 0;
    options.hotkeyMods = 3;
    store.save(options);
    const auto saved = store.load();
    expect(saved.mode == options.mode, "Blocking mode round trip");
    expect(!saved.omniDirectional && !saved.soundFeedback, "Toggle round trip");
    expect(saved.hotkeyVk == 0 && saved.hotkeyMods == 3, "Hotkey round trip");

    for (const char* entry : {"mode=2", "soundFeedback=off", "hotkeyVk=256", "hotkeyMods=8"}) {
        std::ofstream(path) << "[HeimdallReflex]\n" << entry << '\n';
        bool rejected = false;
        try {
            (void)store.load();
        } catch (const std::runtime_error&) {
            rejected = true;
        }
        expect(rejected, entry);
    }
    std::filesystem::remove(path);
    std::cout << "ConfigStore: defaults, round trip, and four invalid values passed\n";
}
