// SPDX-License-Identifier: LGPL-2.1-or-later

#pragma once

#include <cstdint>
#include <stdexcept>
#include <string>

namespace tests
{

// Fixed output from the retired ZIP writer, retaining old-document compatibility coverage
// without keeping that implementation as a test dependency.
inline std::string legacyZipArchive()
{
    static constexpr char bytes[]
        = "\x50\x4b\x03\x04\x14\x00\x00\x00\x08\x00\x70\x77\x91\x5d\x8f\x58\x8c\x03\x0d\x00"
          "\x00\x00\x0b\x00\x00\x00\x0c\x00\x00\x00\x44\x6f\x63\x75\x6d\x65\x6e\x74\x2e\x78"
          "\x6d\x6c\xb3\x71\xc9\x4f\x2e\xcd\x4d\xcd\x2b\xd1\xb7\x03\x00\x50\x4b\x03\x04\x14"
          "\x00\x00\x00\x08\x00\x70\x77\x91\x5d\x71\x78\xe8\x15\x05\x00\x00\x00\x03\x00\x00"
          "\x00\x0e\x00\x00\x00\x66\x69\x72\x73\x74\x2f\x64\x61\x74\x61\x2e\x62\x69\x6e\x4b"
          "\x64\x48\x02\x00\x50\x4b\x03\x04\x14\x00\x00\x00\x08\x00\x70\x77\x91\x5d\x69\x11"
          "\x1f\xb6\x08\x00\x00\x00\x06\x00\x00\x00\x0f\x00\x00\x00\x73\x65\x63\x6f\x6e\x64"
          "\x2f\x64\x61\x74\x61\x2e\x62\x69\x6e\x2b\x4e\x4d\xce\xcf\x4b\x01\x00\x50\x4b\x01"
          "\x02\x14\x03\x14\x00\x00\x00\x08\x00\x70\x77\x91\x5d\x8f\x58\x8c\x03\x0d\x00\x00"
          "\x00\x0b\x00\x00\x00\x0c\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\xb4\x81\x00"
          "\x00\x00\x00\x44\x6f\x63\x75\x6d\x65\x6e\x74\x2e\x78\x6d\x6c\x50\x4b\x01\x02\x14"
          "\x03\x14\x00\x00\x00\x08\x00\x70\x77\x91\x5d\x71\x78\xe8\x15\x05\x00\x00\x00\x03"
          "\x00\x00\x00\x0e\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\xb4\x81\x37\x00\x00"
          "\x00\x66\x69\x72\x73\x74\x2f\x64\x61\x74\x61\x2e\x62\x69\x6e\x50\x4b\x01\x02\x14"
          "\x03\x14\x00\x00\x00\x08\x00\x70\x77\x91\x5d\x69\x11\x1f\xb6\x08\x00\x00\x00\x06"
          "\x00\x00\x00\x0f\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\xb4\x81\x68\x00\x00"
          "\x00\x73\x65\x63\x6f\x6e\x64\x2f\x64\x61\x74\x61\x2e\x62\x69\x6e\x50\x4b\x05\x06"
          "\x00\x00\x00\x00\x03\x00\x03\x00\xb3\x00\x00\x00\x9d\x00\x00\x00\x0e\x00\x73\x74"
          "\x72\x65\x61\x6d\x20\x61\x72\x63\x68\x69\x76\x65";
    return {bytes, sizeof(bytes) - 1};
}

inline std::uint32_t zipInteger(const std::string& bytes, std::size_t offset, unsigned int width)
{
    std::uint32_t value = 0;
    for (unsigned int i = 0; i < width; ++i) {
        value |= static_cast<std::uint32_t>(static_cast<unsigned char>(bytes.at(offset + i)))
            << (i * 8);
    }
    return value;
}

// Transform a small, single-entry ZIP32 archive into flag/descriptor regression fixtures.
// Header offsets follow PKWARE APPNOTE sections 4.3.7, 4.3.9, 4.3.12 and 4.3.16.
inline std::string zipWithFlags(std::string bytes, unsigned char flags, bool descriptor = false)
{
    const auto end = bytes.size() - 22;
    const auto directory = zipInteger(bytes, end + 16, 4);
    if (bytes.substr(0, 4) != std::string("PK\003\004", 4)
        || bytes.substr(directory, 4) != std::string("PK\001\002", 4)
        || bytes.substr(end, 4) != std::string("PK\005\006", 4)
        || zipInteger(bytes, end + 10, 2) != 1) {
        throw std::runtime_error("Expected a single-entry ZIP32 test archive without a comment");
    }
    // Normalize away an existing data descriptor before constructing the requested form.
    // Streaming writers may already have emitted one, leaving zero sizes in the local header.
    const auto payloadEnd = 30 + zipInteger(bytes, 26, 2) + zipInteger(bytes, 28, 2)
        + zipInteger(bytes, directory + 20, 4);
    std::string result = bytes.substr(0, payloadEnd);
    result.replace(14, 12, bytes, directory + 16, 12);
    if (descriptor) {
        result.replace(14, 12, 12, '\0');
        result.append("PK\007\010", 4);
        result.append(bytes, directory + 16, 12);  // CRC, compressed size, uncompressed size.
    }
    const auto newDirectory = static_cast<std::uint32_t>(result.size());
    result.append(bytes, directory, std::string::npos);
    result.at(6) = static_cast<char>((static_cast<unsigned char>(result.at(6)) & ~0x0eU) | flags);
    result.at(newDirectory + 8) = static_cast<char>(
        (static_cast<unsigned char>(result.at(newDirectory + 8)) & ~0x0eU) | flags
    );
    const auto newEnd = result.size() - 22;
    for (unsigned int shift = 0; shift < 32; shift += 8) {
        result.at(newEnd + 16 + shift / 8) = static_cast<char>((newDirectory >> shift) & 0xffU);
    }
    return result;
}

}  // namespace tests
