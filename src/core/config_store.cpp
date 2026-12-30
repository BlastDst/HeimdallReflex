#include "config_store.hpp"

#include <charconv>
#include <fstream>
#include <stdexcept>
#include <string_view>
#include <utility>

namespace heimdall {
namespace {

std::string_view trim(std::string_view text) {
    constexpr std::string_view whitespace = " \t\r";
    const auto begin = text.find_first_not_of(whitespace);
    if (begin == text.npos) return {};
    return text.substr(begin, text.find_last_not_of(whitespace) - begin + 1);
}

std::uint32_t parseValue(std::string_view key, std::string_view value, std::uint32_t maximum) {
    std::uint32_t number;
    if (!value.empty()) {
        const auto result = std::from_chars(value.data(), value.data() + value.size(), number);
        if (result.ec == std::errc{} && result.ptr == value.data() + value.size() && number <= maximum) {
            return number;
        }
    }
    throw std::runtime_error("config.ini: invalid value for " + std::string(key));
}

} // namespace

ConfigStore::ConfigStore(std::filesystem::path path) : path_(std::move(path)) {}

UserConfig ConfigStore::load() const {
    UserConfig config;
    if (!std::filesystem::exists(path_)) return config;

    std::ifstream input(path_);
    if (!input) throw std::runtime_error("config.ini: open for reading failed");
    input.exceptions(std::ios::badbit);
    for (std::string line; std::getline(input, line);) {
        const auto entry = trim(line);
        if (entry.empty() || entry.front() == ';' || entry.front() == '#' || entry == "[HeimdallReflex]") {
            continue;
        }
        const auto separator = entry.find('=');
        if (separator == entry.npos) throw std::runtime_error("config.ini: expected key=value");
        const auto key = trim(entry.substr(0, separator));
        const auto value = trim(entry.substr(separator + 1));
        if (key == "mode") {
            config.mode = static_cast<ParryMode>(parseValue(key, value, 1));
        } else if (key == "omniDirectional") {
            config.omniDirectional = parseValue(key, value, 1) == 1;
        } else if (key == "soundFeedback") {
            config.soundFeedback = parseValue(key, value, 1) == 1;
        } else if (key == "hotkeyVk") {
            config.hotkeyVk = parseValue(key, value, 0xfe);
        } else if (key == "hotkeyMods") {
            config.hotkeyMods = parseValue(key, value, 7); // MOD_ALT | MOD_CONTROL | MOD_SHIFT
        } else {
            throw std::runtime_error("config.ini: unknown key " + std::string(key));
        }
    }
    return config;
}

void ConfigStore::save(const UserConfig& config) const {
    std::ofstream output(path_);
    if (!output) throw std::runtime_error("config.ini: open for writing failed");
    output << "[HeimdallReflex]\n"
           << "mode=" << static_cast<unsigned>(config.mode) << '\n'
           << "omniDirectional=" << config.omniDirectional << '\n'
           << "soundFeedback=" << config.soundFeedback << '\n'
           << "hotkeyVk=" << config.hotkeyVk << '\n'
           << "hotkeyMods=" << config.hotkeyMods << '\n';
    output.close();
    if (!output) throw std::runtime_error("config.ini: write failed");
}

} // namespace heimdall
