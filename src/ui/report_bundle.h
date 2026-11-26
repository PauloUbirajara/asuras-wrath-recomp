#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace asura::ui {

// One file of a report .zip: either a file on disk or text made here.
struct ZipEntry {
  std::string name;            // path inside the zip, with '/'
  std::filesystem::path file;  // read from disk when set
  std::string text;            // else this
};

// Writes a .zip (deflated, no zlib needed). Files that can't be read are
// skipped and listed in *skipped. False, with *error, if the zip can't be
// written.
bool WriteZip(const std::filesystem::path& out, const std::vector<ZipEntry>& entries,
              std::string* error, std::vector<std::string>* skipped = nullptr);

// Raw deflate (RFC 1951) of data: LZ77 with fixed Huffman codes.
std::vector<uint8_t> Deflate(const uint8_t* data, size_t size);
uint32_t Crc32(const uint8_t* data, size_t size, uint32_t crc = 0);

}  // namespace asura::ui
