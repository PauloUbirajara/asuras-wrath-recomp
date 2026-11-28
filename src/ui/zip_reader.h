// Reading .zip files: the central directory, and an entry's data streamed out
// (stored or deflated; zip64 included). For downloadable content handed over
// as the zips it is distributed in (one to two GB each), so nothing is held in
// memory whole.
#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

namespace asura::ui {

struct ZipFileEntry {
  std::string name;  // path inside the zip, with '/'
  uint64_t compressed = 0;
  uint64_t size = 0;
  uint64_t local_header = 0;  // offset of its local header
  uint32_t crc = 0;
  uint16_t method = 0;  // 0 stored, 8 deflated
  bool encrypted = false;
  bool directory() const { return !name.empty() && name.back() == '/'; }
};

// Whether the file starts like a zip ("PK\3\4", or an empty zip's "PK\5\6").
bool IsZipFile(const std::filesystem::path& path);

// The files (and folders) in a zip.
bool ListZip(const std::filesystem::path& zip, std::vector<ZipFileEntry>* entries,
             std::string* error);

// Streams one entry's data to `sink`, in pieces, in order. `sink` returns
// false to stop early (the read then still succeeds, unchecked). A complete
// read is checked against the entry's CRC-32.
using ZipSink = std::function<bool(const uint8_t* data, size_t size)>;
bool ReadZipEntry(const std::filesystem::path& zip, const ZipFileEntry& entry, const ZipSink& sink,
                  std::string* error);

}  // namespace asura::ui
