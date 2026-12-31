#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>

namespace heimdall {

using Address = std::uint64_t;

class IMemoryAccessor {
public:
    virtual ~IMemoryAccessor() = default;
    virtual bool read(Address address, void* data, std::size_t size) const = 0;
    virtual bool write(Address address, const void* data, std::size_t size) = 0;
};

inline std::runtime_error memoryError(const char* operation, Address address) {
    return std::runtime_error(std::string(operation) + " at address " + std::to_string(address));
}

class MemoryReadError : public std::runtime_error {
public:
    MemoryReadError(const char* operation, Address address) : std::runtime_error(memoryError(operation, address)) {}
};

template<class T> T load(const IMemoryAccessor& memory, Address address) {
    T value;
    if (!memory.read(address, &value, sizeof(value))) throw MemoryReadError("Read failed", address);
    return value;
}

inline std::vector<std::byte> readBytes(const IMemoryAccessor& memory, Address address, std::size_t size) {
    std::vector<std::byte> bytes(size);
    if (!memory.read(address, bytes.data(), size)) throw MemoryReadError("Read failed", address);
    return bytes;
}

} // namespace heimdall
