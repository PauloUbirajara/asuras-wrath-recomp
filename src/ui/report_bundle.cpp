#include "report_bundle.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstring>
#include <ctime>
#include <fstream>

namespace asura::ui {
namespace {

class BitWriter {
 public:
  explicit BitWriter(std::vector<uint8_t>& out) : out_(out) {}
  // Value's low n bits, least significant first.
  void Put(uint32_t value, int n) {
    acc_ |= uint64_t(value) << count_;
    count_ += n;
    while (count_ >= 8) {
      out_.push_back(uint8_t(acc_));
      acc_ >>= 8;
      count_ -= 8;
    }
  }
  // A Huffman code (written most significant bit first).
  void PutCode(uint32_t code, int n) {
    uint32_t reversed = 0;
    for (int i = 0; i < n; ++i) reversed |= ((code >> i) & 1u) << (n - 1 - i);
    Put(reversed, n);
  }
  void Flush() {
    if (count_ > 0) out_.push_back(uint8_t(acc_));
    acc_ = 0;
    count_ = 0;
  }

 private:
  std::vector<uint8_t>& out_;
  uint64_t acc_ = 0;
  int count_ = 0;
};

constexpr uint16_t kLengthBase[29] = {3,  4,  5,  6,  7,  8,  9,  10, 11,  13,  15,  17,  19,  23, 27,
                                      31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
constexpr uint8_t kLengthExtra[29] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2,
                                      2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
constexpr uint16_t kDistBase[30] = {1,    2,    3,    4,    5,    7,     9,     13,    17,  25,
                                    33,   49,   65,   97,   129,  193,   257,   385,   513, 769,
                                    1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
constexpr uint8_t kDistExtra[30] = {0, 0, 0, 0, 1, 1, 2, 2,  3,  3,  4,  4,  5,  5,  6,
                                    6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};

void PutLiteral(BitWriter& bits, uint32_t symbol) {
  if (symbol < 144) {
    bits.PutCode(0x30 + symbol, 8);
  } else if (symbol < 256) {
    bits.PutCode(0x190 + (symbol - 144), 9);
  } else if (symbol < 280) {
    bits.PutCode(symbol - 256, 7);
  } else {
    bits.PutCode(0xC0 + (symbol - 280), 8);
  }
}

void PutMatch(BitWriter& bits, int length, int distance) {
  int l = 28;
  while (kLengthBase[l] > length) --l;
  PutLiteral(bits, 257 + l);
  if (kLengthExtra[l]) bits.Put(length - kLengthBase[l], kLengthExtra[l]);
  int d = 29;
  while (kDistBase[d] > distance) --d;
  bits.PutCode(d, 5);
  if (kDistExtra[d]) bits.Put(distance - kDistBase[d], kDistExtra[d]);
}

void Put16(std::vector<uint8_t>& out, uint32_t v) {
  out.push_back(uint8_t(v));
  out.push_back(uint8_t(v >> 8));
}
void Put32(std::vector<uint8_t>& out, uint32_t v) {
  Put16(out, v & 0xFFFF);
  Put16(out, v >> 16);
}

// MS-DOS date and time (local), as zip wants them.
void DosTime(std::filesystem::file_time_type when, uint16_t* time, uint16_t* date) {
  const auto system = std::chrono::time_point_cast<std::chrono::system_clock::duration>(
      when - std::filesystem::file_time_type::clock::now() + std::chrono::system_clock::now());
  const std::time_t t = std::chrono::system_clock::to_time_t(system);
  const std::tm* tm = std::localtime(&t);
  if (!tm || tm->tm_year < 80) {
    *time = 0;
    *date = (1 << 5) | 1;  // 1980-01-01
    return;
  }
  *time = uint16_t((tm->tm_hour << 11) | (tm->tm_min << 5) | (tm->tm_sec / 2));
  *date = uint16_t(((tm->tm_year - 80) << 9) | ((tm->tm_mon + 1) << 5) | tm->tm_mday);
}

}  // namespace

uint32_t Crc32(const uint8_t* data, size_t size, uint32_t crc) {
  static const std::array<uint32_t, 256> table = [] {
    std::array<uint32_t, 256> t{};
    for (uint32_t i = 0; i < 256; ++i) {
      uint32_t c = i;
      for (int k = 0; k < 8; ++k) c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
      t[i] = c;
    }
    return t;
  }();
  crc = ~crc;
  for (size_t i = 0; i < size; ++i) crc = table[(crc ^ data[i]) & 0xFF] ^ (crc >> 8);
  return ~crc;
}

std::vector<uint8_t> Deflate(const uint8_t* data, size_t size) {
  constexpr int kWindow = 32768, kHashBits = 15, kMaxChain = 48, kMinMatch = 3, kMaxMatch = 258;
  std::vector<uint8_t> out;
  out.reserve(size / 3 + 64);
  BitWriter bits(out);
  bits.Put(1, 1);  // the last block
  bits.Put(1, 2);  // fixed Huffman codes
  std::vector<int32_t> head(size_t(1) << kHashBits, -1);
  std::vector<int32_t> prev(kWindow, -1);
  auto hash = [&](size_t i) {
    const uint32_t v = uint32_t(data[i]) << 16 | uint32_t(data[i + 1]) << 8 | data[i + 2];
    return (v * 2654435761u) >> (32 - kHashBits);
  };
  auto insert = [&](size_t i) {
    if (i + 2 >= size) return;
    const uint32_t h = hash(i);
    prev[i & (kWindow - 1)] = head[h];
    head[h] = int32_t(i);
  };
  size_t i = 0;
  while (i < size) {
    int best_len = 0, best_dist = 0;
    if (i + kMinMatch <= size) {
      const int max_len = int(std::min<size_t>(kMaxMatch, size - i));
      int32_t candidate = head[hash(i)];
      for (int chain = 0; chain < kMaxChain && candidate >= 0; ++chain) {
        const size_t dist = i - size_t(candidate);
        if (dist == 0 || dist > size_t(kWindow)) break;
        const uint8_t* a = data + candidate;
        const uint8_t* b = data + i;
        if (a[best_len] == b[best_len]) {
          int len = 0;
          while (len < max_len && a[len] == b[len]) ++len;
          if (len > best_len) {
            best_len = len;
            best_dist = int(dist);
            if (len == max_len) break;
          }
        }
        const int32_t next = prev[size_t(candidate) & (kWindow - 1)];
        if (next >= candidate) break;  // overwritten slot: older than the window
        candidate = next;
      }
    }
    if (best_len >= kMinMatch) {
      PutMatch(bits, best_len, best_dist);
      for (int k = 0; k < best_len; ++k) insert(i + k);
      i += best_len;
    } else {
      PutLiteral(bits, data[i]);
      insert(i);
      ++i;
    }
  }
  PutLiteral(bits, 256);  // end of block
  bits.Flush();
  return out;
}

bool WriteZip(const std::filesystem::path& out_path, const std::vector<ZipEntry>& entries,
              std::string* error, std::vector<std::string>* skipped) {
  std::error_code ec;
  std::filesystem::create_directories(out_path.parent_path(), ec);
  const std::filesystem::path partial = out_path.string() + ".part";
  std::ofstream out(partial, std::ios::binary | std::ios::trunc);
  if (!out) {
    if (error) *error = "can't write " + partial.string();
    return false;
  }
  std::vector<uint8_t> central;
  uint32_t offset = 0;
  uint16_t count = 0;
  const auto now = std::filesystem::file_time_type::clock::now();
  for (const ZipEntry& entry : entries) {
    std::vector<uint8_t> data;
    auto when = now;
    if (!entry.file.empty()) {
      std::ifstream in(entry.file, std::ios::binary);
      if (!in) {
        if (skipped) skipped->push_back(entry.name);
        continue;
      }
      data.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
      when = std::filesystem::last_write_time(entry.file, ec);
      if (ec) when = now;
    } else {
      data.assign(entry.text.begin(), entry.text.end());
    }
    const uint32_t crc = Crc32(data.data(), data.size());
    std::vector<uint8_t> packed = Deflate(data.data(), data.size());
    uint16_t method = 8;
    if (packed.size() >= data.size()) {
      packed = data;  // stored
      method = 0;
    }
    uint16_t dos_time, dos_date;
    DosTime(when, &dos_time, &dos_date);
    std::vector<uint8_t> local;
    Put32(local, 0x04034B50);
    Put16(local, 20);      // version needed
    Put16(local, 0x0800);  // UTF-8 names
    Put16(local, method);
    Put16(local, dos_time);
    Put16(local, dos_date);
    Put32(local, crc);
    Put32(local, uint32_t(packed.size()));
    Put32(local, uint32_t(data.size()));
    Put16(local, uint16_t(entry.name.size()));
    Put16(local, 0);
    local.insert(local.end(), entry.name.begin(), entry.name.end());
    out.write(reinterpret_cast<const char*>(local.data()), std::streamsize(local.size()));
    out.write(reinterpret_cast<const char*>(packed.data()), std::streamsize(packed.size()));

    Put32(central, 0x02014B50);
    Put16(central, 20);  // made by
    Put16(central, 20);
    Put16(central, 0x0800);
    Put16(central, method);
    Put16(central, dos_time);
    Put16(central, dos_date);
    Put32(central, crc);
    Put32(central, uint32_t(packed.size()));
    Put32(central, uint32_t(data.size()));
    Put16(central, uint16_t(entry.name.size()));
    Put16(central, 0);  // extra
    Put16(central, 0);  // comment
    Put16(central, 0);  // disk
    Put16(central, 0);  // internal attributes
    Put32(central, 0);  // external attributes
    Put32(central, offset);
    central.insert(central.end(), entry.name.begin(), entry.name.end());
    offset += uint32_t(local.size() + packed.size());
    ++count;
  }
  std::vector<uint8_t> end;
  Put32(end, 0x06054B50);
  Put16(end, 0);
  Put16(end, 0);
  Put16(end, count);
  Put16(end, count);
  Put32(end, uint32_t(central.size()));
  Put32(end, offset);
  Put16(end, 0);
  out.write(reinterpret_cast<const char*>(central.data()), std::streamsize(central.size()));
  out.write(reinterpret_cast<const char*>(end.data()), std::streamsize(end.size()));
  out.close();
  if (!out) {
    if (error) *error = "can't write " + partial.string();
    std::filesystem::remove(partial, ec);
    return false;
  }
  std::filesystem::rename(partial, out_path, ec);
  if (ec) {
    if (error) *error = ec.message();
    return false;
  }
  return true;
}

}  // namespace asura::ui
