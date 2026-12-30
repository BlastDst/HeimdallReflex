#include "recovery_journal.hpp"
#include "win32_error.hpp"
#include <array>
#include <cstring>
#include <fstream>
#include <limits>

namespace heimdall {
namespace {
constexpr std::array<char, 8> magic{'H','R','R','E','C','0','0','1'};
constexpr std::uint32_t maxEdits = 4096;
constexpr std::uint32_t maxBytes = 16 * 1024 * 1024;

template<class T> void append(std::vector<std::byte>& bytes, const T& value) {
    const auto raw = std::as_bytes(std::span(&value, 1));
    bytes.insert(bytes.end(), raw.begin(), raw.end());
}
class Reader {
public:
    explicit Reader(std::span<const std::byte> bytes) : bytes_(bytes) {}
    template<class T> T value() {
        T result;
        const auto raw = take(sizeof(T));
        std::memcpy(&result, raw.data(), sizeof(T));
        return result;
    }
    std::span<const std::byte> take(std::size_t count) {
        if (count > bytes_.size()) throw std::runtime_error("Recovery journal is truncated");
        const auto result = bytes_.first(count);
        bytes_ = bytes_.subspan(count);
        return result;
    }
    bool empty() const { return bytes_.empty(); }
private:
    std::span<const std::byte> bytes_;
};
}

void RecoveryJournal::save(const RecoveryRecord& record) const {
    std::vector<std::byte> bytes;
    for (const auto c : magic) append(bytes, c);
    append(bytes, record.process.pid);
    append(bytes, record.process.created);
    append(bytes, record.imageBase);
    append(bytes, record.heroDcb);
    append(bytes, static_cast<std::uint8_t>(record.mode));
    append(bytes, static_cast<std::uint8_t>(record.omniDirectional));
    append(bytes, static_cast<std::uint32_t>(record.edits.size()));
    for (const auto& edit : record.edits) {
        append(bytes, edit.address);
        append(bytes, static_cast<std::uint32_t>(edit.original.size()));
        bytes.insert(bytes.end(), edit.original.begin(), edit.original.end());
        bytes.insert(bytes.end(), edit.replacement.begin(), edit.replacement.end());
    }
    const auto temporary = std::filesystem::path(path_.wstring() + L".tmp");
    const auto file = CreateFileW(temporary.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                                  FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) throw win32Error("Create recovery journal");
    DWORD written;
    const bool wrote = WriteFile(file, bytes.data(), static_cast<DWORD>(bytes.size()), &written, nullptr);
    const auto writeError = GetLastError();
    const bool flushed = wrote && written == bytes.size() && FlushFileBuffers(file);
    const auto flushError = GetLastError();
    CloseHandle(file);
    if (!wrote || written != bytes.size()) throw win32Error("Write recovery journal", writeError);
    if (!flushed) throw win32Error("Flush recovery journal", flushError);
    if (!MoveFileExW(temporary.c_str(), path_.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
        throw win32Error("Publish recovery journal");
}

std::optional<RecoveryRecord> RecoveryJournal::load() const {
    if (!std::filesystem::exists(path_)) return std::nullopt;
    const auto size = std::filesystem::file_size(path_);
    if (size > maxBytes) throw std::runtime_error("Recovery journal exceeds size limit");
    std::vector<std::byte> bytes(static_cast<std::size_t>(size));
    std::ifstream file(path_, std::ios::binary);
    if (!file.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size())))
        throw std::runtime_error("Read recovery journal failed");
    Reader input(bytes);
    for (const auto c : magic) {
        if (input.value<char>() != c) throw std::runtime_error("Recovery journal format mismatch");
    }
    RecoveryRecord record{};
    record.process.pid = input.value<std::uint32_t>();
    record.process.created = input.value<std::uint64_t>();
    record.imageBase = input.value<Address>();
    record.heroDcb = input.value<Address>();
    const auto mode = input.value<std::uint8_t>();
    const auto omni = input.value<std::uint8_t>();
    const auto count = input.value<std::uint32_t>();
    if (!record.process.pid || !record.process.created || mode > 1 || omni > 1 || !count || count > maxEdits)
        throw std::runtime_error("Recovery journal has invalid session fields");
    record.mode = static_cast<ParryMode>(mode);
    record.omniDirectional = omni != 0;
    for (std::uint32_t i = 0; i < count; ++i) {
        const auto address = input.value<Address>();
        const auto length = input.value<std::uint32_t>();
        if (!address || !length || length > maxBytes || address > std::numeric_limits<Address>::max() - length)
            throw std::runtime_error("Recovery journal has invalid patch range");
        for (const auto& previous : record.edits) {
            if (address < previous.address + previous.original.size() && previous.address < address + length)
                throw std::runtime_error("Recovery journal patch ranges overlap");
        }
        const auto original = input.take(length);
        const auto replacement = input.take(length);
        record.edits.push_back({address, {original.begin(), original.end()},
                                         {replacement.begin(), replacement.end()}});
    }
    if (!input.empty()) throw std::runtime_error("Recovery journal has trailing data");
    return record;
}

void RecoveryJournal::remove() const { std::filesystem::remove(path_); }

} // namespace heimdall
