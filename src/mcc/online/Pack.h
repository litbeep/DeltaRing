#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

// Windows XPRESS_HUFF compression loaded dynamically from cabinet.dll, plus a fast 64-bit hash.
namespace MCC::Online::Pack {
    bool Available();
    bool Pack(const void* data, size_t size, std::vector<uint8_t>& out);
    bool Unpack(const void* data, size_t size, void* out, size_t out_size);
    uint64_t Hash(const void* data, size_t size);
}
