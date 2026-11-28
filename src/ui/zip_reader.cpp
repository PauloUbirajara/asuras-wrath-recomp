#include "ui/zip_reader.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <fstream>
#include <memory>

#include "ui/report_bundle.h"  // Crc32

namespace asura::ui {
namespace fs = std::filesystem;

namespace {

uint16_t Le16(const uint8_t* p) { return uint16_t(p[0] | p[1] << 8); }
uint32_t Le32(const uint8_t* p) { return uint32_t(Le16(p)) | uint32_t(Le16(p + 2)) << 16; }
uint64_t Le64(const uint8_t* p) { return uint64_t(Le32(p)) | uint64_t(Le32(p + 4)) << 32; }

bool ReadAt(std::ifstream& in, uint64_t offset, void* out, size_t size) {
  in.clear();
  in.seekg(std::streamoff(offset));
  return bool(in.read(static_cast<char*>(out), std::streamsize(size)));
}

// Raw deflate (RFC 1951), streamed: input read from the file as needed, output
// through a window of the last 32 KB, handed to the sink in large pieces.
// Huffman decoding as in stb_image's zlib reader: a 9-bit lookup table, longer
// codes by canonical order.
class Inflater {
 public:
  Inflater(std::ifstream& in, uint64_t offset, uint64_t compressed)
      : in_(in), remaining_(compressed) {
    in_.clear();
    in_.seekg(std::streamoff(offset));
    input_.resize(1 << 20);
    output_.resize(kWindow + (4 << 20));
  }

  // 1 done, 0 stopped by the sink, -1 error (*error).
  int Run(const ZipSink& sink, std::string* error) {
    sink_ = &sink;
    int final_block = 0;
    do {
      final_block = int(Bits(1));
      const uint32_t type = Bits(2);
      int result;
      if (type == 0) {
        result = Stored();
      } else if (type == 1) {
        if (!fixed_built_) BuildFixed();
        result = Codes(fixed_lit_, fixed_dist_);
      } else if (type == 2) {
        result = Dynamic();
      } else {
        result = Fail("bad block type");
      }
      if (result <= 0) {
        if (result < 0 && error) *error = error_;
        return result;
      }
    } while (!final_block);
    if (overrun_ > 8) {
      if (error) *error = "the compressed data ends early (damaged zip?)";
      return -1;
    }
    if (!Flush(true)) return 0;
    return 1;
  }

 private:
  static constexpr size_t kWindow = 32768;
  static constexpr int kFastBits = 9;
  static constexpr int kSymbols = 288;

  struct Huffman {
    uint16_t fast[1 << kFastBits];
    uint16_t firstcode[16];
    int maxcode[17];
    uint16_t firstsymbol[16];
    uint8_t size[kSymbols];
    uint16_t value[kSymbols];
  };

  int Fail(const char* why) {
    error_ = std::string("damaged compressed data (") + why + ")";
    return -1;
  }

  uint8_t NextByte() {
    if (input_pos_ == input_len_) {
      const size_t want = size_t(std::min<uint64_t>(input_.size(), remaining_));
      if (want == 0 || !in_.read(reinterpret_cast<char*>(input_.data()), std::streamsize(want))) {
        ++overrun_;  // past the end: zeros (checked once done)
        return 0;
      }
      remaining_ -= want;
      input_pos_ = 0;
      input_len_ = want;
    }
    return input_[input_pos_++];
  }
  void Fill() {
    while (count_ <= 56) {
      buffer_ |= uint64_t(NextByte()) << count_;
      count_ += 8;
    }
  }
  uint32_t Bits(int n) {
    if (count_ < n) Fill();
    const uint32_t v = uint32_t(buffer_ & ((uint64_t(1) << n) - 1));
    buffer_ >>= n;
    count_ -= n;
    return v;
  }

  static int Reverse16(int n) {
    n = ((n & 0xAAAA) >> 1) | ((n & 0x5555) << 1);
    n = ((n & 0xCCCC) >> 2) | ((n & 0x3333) << 2);
    n = ((n & 0xF0F0) >> 4) | ((n & 0x0F0F) << 4);
    n = ((n & 0xFF00) >> 8) | ((n & 0x00FF) << 8);
    return n;
  }
  static int Reverse(int code, int bits) { return Reverse16(code) >> (16 - bits); }

  bool Build(Huffman* z, const uint8_t* lengths, int count) {
    int sizes[17] = {};
    int next_code[16];
    std::memset(z->fast, 0, sizeof(z->fast));
    for (int i = 0; i < count; ++i) ++sizes[lengths[i]];
    sizes[0] = 0;
    for (int i = 1; i < 16; ++i) {
      if (sizes[i] > (1 << i)) return false;
    }
    int code = 0, k = 0;
    for (int i = 1; i < 16; ++i) {
      next_code[i] = code;
      z->firstcode[i] = uint16_t(code);
      z->firstsymbol[i] = uint16_t(k);
      code += sizes[i];
      if (sizes[i] && code - 1 >= (1 << i)) return false;
      z->maxcode[i] = code << (16 - i);
      code <<= 1;
      k += sizes[i];
    }
    z->maxcode[16] = 0x10000;
    for (int i = 0; i < count; ++i) {
      const int s = lengths[i];
      if (!s) continue;
      const int c = next_code[s] - z->firstcode[s] + z->firstsymbol[s];
      z->size[c] = uint8_t(s);
      z->value[c] = uint16_t(i);
      if (s <= kFastBits) {
        for (int j = Reverse(next_code[s], s); j < (1 << kFastBits); j += 1 << s) {
          z->fast[j] = uint16_t(s << kFastBits | i);
        }
      }
      ++next_code[s];
    }
    return true;
  }

  int Decode(const Huffman& z) {
    if (count_ < 16) Fill();
    const int b = z.fast[buffer_ & ((1 << kFastBits) - 1)];
    if (b) {
      const int s = b >> kFastBits;
      buffer_ >>= s;
      count_ -= s;
      return b & ((1 << kFastBits) - 1);
    }
    const int k = Reverse16(int(buffer_ & 0xFFFF));
    int s = kFastBits + 1;
    while (k >= z.maxcode[s]) ++s;
    if (s >= 16) return -1;
    const int c = (k >> (16 - s)) - z.firstcode[s] + z.firstsymbol[s];
    if (c >= kSymbols || z.size[c] != s) return -1;
    buffer_ >>= s;
    count_ -= s;
    return z.value[c];
  }

  void BuildFixed() {
    uint8_t lengths[kSymbols];
    int i = 0;
    for (; i <= 143; ++i) lengths[i] = 8;
    for (; i <= 255; ++i) lengths[i] = 9;
    for (; i <= 279; ++i) lengths[i] = 7;
    for (; i <= 287; ++i) lengths[i] = 8;
    Build(&fixed_lit_, lengths, kSymbols);
    uint8_t dist[32];
    std::fill(std::begin(dist), std::end(dist), uint8_t(5));
    Build(&fixed_dist_, dist, 32);
    fixed_built_ = true;
  }

  // Hands the new output to the sink, keeping the last 32 KB for matches.
  bool Flush(bool all) {
    if (!all && pos_ < output_.size() - 512) return true;
    if (pos_ > flushed_ && !(*sink_)(output_.data() + flushed_, pos_ - flushed_)) return false;
    if (pos_ > kWindow) {
      std::memmove(output_.data(), output_.data() + pos_ - kWindow, kWindow);
      pos_ = kWindow;
    }
    flushed_ = pos_;
    return true;
  }

  int Stored() {
    // To the byte boundary, then LEN and its complement.
    Bits(count_ & 7);
    const uint32_t len = Bits(16);
    const uint32_t nlen = Bits(16);
    if ((len ^ 0xFFFF) != nlen) return Fail("stored block length");
    for (uint32_t i = 0; i < len; ++i) {
      if (!Flush(false)) return 0;
      output_[pos_++] = uint8_t(Bits(8));
      ++total_;
    }
    return 1;
  }

  int Dynamic() {
    static const uint8_t kOrder[19] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};
    const int hlit = int(Bits(5)) + 257;
    const int hdist = int(Bits(5)) + 1;
    const int hclen = int(Bits(4)) + 4;
    uint8_t code_lengths[19] = {};
    for (int i = 0; i < hclen; ++i) code_lengths[kOrder[i]] = uint8_t(Bits(3));
    Huffman lengths_code;
    if (!Build(&lengths_code, code_lengths, 19)) return Fail("code lengths");
    uint8_t lengths[286 + 32] = {};
    int n = 0;
    while (n < hlit + hdist) {
      const int c = Decode(lengths_code);
      if (c < 0 || c >= 19) return Fail("code lengths");
      if (c < 16) {
        lengths[n++] = uint8_t(c);
        continue;
      }
      int repeat;
      uint8_t fill = 0;
      if (c == 16) {
        if (n == 0) return Fail("code lengths");
        repeat = 3 + int(Bits(2));
        fill = lengths[n - 1];
      } else if (c == 17) {
        repeat = 3 + int(Bits(3));
      } else {
        repeat = 11 + int(Bits(7));
      }
      if (n + repeat > hlit + hdist) return Fail("code lengths");
      std::memset(lengths + n, fill, size_t(repeat));
      n += repeat;
    }
    if (!Build(&lit_, lengths, hlit)) return Fail("literal codes");
    if (!Build(&dist_, lengths + hlit, hdist)) return Fail("distance codes");
    return Codes(lit_, dist_);
  }

  int Codes(const Huffman& lit, const Huffman& dist) {
    static const uint16_t kLengthBase[29] = {3,  4,  5,  6,  7,  8,  9,  10, 11,  13,
                                             15, 17, 19, 23, 27, 31, 35, 43, 51,  59,
                                             67, 83, 99, 115, 131, 163, 195, 227, 258};
    static const uint8_t kLengthExtra[29] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2,
                                             2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
    static const uint16_t kDistBase[30] = {1,    2,    3,    4,    5,    7,     9,     13,
                                           17,   25,   33,   49,   65,   97,    129,   193,
                                           257,  385,  513,  769,  1025, 1537,  2049,  3073,
                                           4097, 6145, 8193, 12289, 16385, 24577};
    static const uint8_t kDistExtra[30] = {0, 0, 0, 0, 1, 1, 2, 2,  3,  3,  4,  4,  5,  5,  6,
                                           6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};
    for (;;) {
      if (!Flush(false)) return 0;
      const int sym = Decode(lit);
      if (sym < 0) return Fail("literal code");
      if (sym < 256) {
        output_[pos_++] = uint8_t(sym);
        ++total_;
        continue;
      }
      if (sym == 256) return 1;
      if (sym > 285) return Fail("length code");
      const int length = kLengthBase[sym - 257] + int(Bits(kLengthExtra[sym - 257]));
      const int dsym = Decode(dist);
      if (dsym < 0 || dsym >= 30) return Fail("distance code");
      const size_t distance = kDistBase[dsym] + Bits(kDistExtra[dsym]);
      if (distance > total_ || distance > pos_) return Fail("distance too far back");
      uint8_t* out = output_.data() + pos_;
      const uint8_t* from = out - distance;
      for (int i = 0; i < length; ++i) out[i] = from[i];  // may overlap: byte by byte
      pos_ += size_t(length);
      total_ += uint64_t(length);
    }
  }

  std::ifstream& in_;
  uint64_t remaining_;
  std::vector<uint8_t> input_;
  size_t input_pos_ = 0, input_len_ = 0;
  size_t overrun_ = 0;
  uint64_t buffer_ = 0;
  int count_ = 0;
  std::vector<uint8_t> output_;
  size_t pos_ = 0, flushed_ = 0;
  uint64_t total_ = 0;
  const ZipSink* sink_ = nullptr;
  bool fixed_built_ = false;
  Huffman fixed_lit_, fixed_dist_, lit_, dist_;
  std::string error_;
};

}  // namespace

bool IsZipFile(const fs::path& path) {
  std::ifstream in(path, std::ios::binary);
  uint8_t magic[4] = {};
  if (!in.read(reinterpret_cast<char*>(magic), 4)) return false;
  return magic[0] == 'P' && magic[1] == 'K' &&
         ((magic[2] == 3 && magic[3] == 4) || (magic[2] == 5 && magic[3] == 6));
}

bool ListZip(const fs::path& zip, std::vector<ZipFileEntry>* entries, std::string* error) {
  auto fail = [&](const std::string& why) {
    if (error) *error = why;
    return false;
  };
  std::ifstream in(zip, std::ios::binary);
  if (!in) return fail("can't open " + zip.string());
  std::error_code ec;
  const uint64_t file_size = fs::file_size(zip, ec);
  if (ec || file_size < 22) return fail("not a zip file");

  // The end of central directory record: within the last 64 KB + 22 bytes
  // (a comment may follow it).
  const uint64_t tail_size = std::min<uint64_t>(file_size, 65535 + 22);
  std::vector<uint8_t> tail(size_t(tail_size), 0);
  if (!ReadAt(in, file_size - tail_size, tail.data(), tail.size())) return fail("can't read the zip");
  int64_t eocd = -1;
  for (int64_t i = int64_t(tail.size()) - 22; i >= 0; --i) {
    if (Le32(&tail[size_t(i)]) == 0x06054B50) {
      eocd = i;
      break;
    }
  }
  if (eocd < 0) return fail("not a zip file (or an incomplete one)");
  const uint8_t* e = &tail[size_t(eocd)];
  uint64_t count = Le16(e + 10);
  uint64_t cd_size = Le32(e + 12);
  uint64_t cd_offset = Le32(e + 16);
  if (count == 0xFFFF || cd_size == 0xFFFFFFFF || cd_offset == 0xFFFFFFFF) {
    // Zip64: a locator right before it points to the zip64 end record.
    const uint64_t eocd_at = file_size - tail_size + uint64_t(eocd);
    uint8_t locator[20];
    if (eocd_at < 20 || !ReadAt(in, eocd_at - 20, locator, 20) || Le32(locator) != 0x07064B50) {
      return fail("damaged zip64 directory");
    }
    uint8_t end64[56];
    if (!ReadAt(in, Le64(locator + 8), end64, 56) || Le32(end64) != 0x06064B50) {
      return fail("damaged zip64 directory");
    }
    count = Le64(end64 + 32);
    cd_size = Le64(end64 + 40);
    cd_offset = Le64(end64 + 48);
  }
  if (cd_offset + cd_size > file_size || cd_size > (256u << 20)) return fail("damaged zip directory");
  std::vector<uint8_t> cd(static_cast<size_t>(cd_size));
  if (!ReadAt(in, cd_offset, cd.data(), cd.size())) return fail("can't read the zip directory");

  entries->clear();
  size_t p = 0;
  for (uint64_t i = 0; i < count; ++i) {
    if (p + 46 > cd.size() || Le32(&cd[p]) != 0x02014B50) return fail("damaged zip directory");
    const uint8_t* h = &cd[p];
    ZipFileEntry entry;
    entry.encrypted = (Le16(h + 8) & 1) != 0;
    entry.method = Le16(h + 10);
    entry.crc = Le32(h + 16);
    entry.compressed = Le32(h + 20);
    entry.size = Le32(h + 24);
    const size_t name_len = Le16(h + 28), extra_len = Le16(h + 30), comment_len = Le16(h + 32);
    entry.local_header = Le32(h + 42);
    if (p + 46 + name_len + extra_len + comment_len > cd.size()) return fail("damaged zip directory");
    entry.name.assign(reinterpret_cast<const char*>(h + 46), name_len);
    std::replace(entry.name.begin(), entry.name.end(), '\\', '/');
    // Zip64 extra field: the 64-bit values of those set to 0xFFFFFFFF, in order.
    const uint8_t* x = h + 46 + name_len;
    for (size_t q = 0; q + 4 <= extra_len;) {
      const uint16_t id = Le16(x + q), len = Le16(x + q + 2);
      if (q + 4 + len > extra_len) break;
      if (id == 0x0001) {
        const uint8_t* v = x + q + 4;
        size_t at = 0;
        auto take = [&](uint64_t* field) {
          if (*field == 0xFFFFFFFF && at + 8 <= len) {
            *field = Le64(v + at);
            at += 8;
          }
        };
        take(&entry.size);
        take(&entry.compressed);
        take(&entry.local_header);
      }
      q += 4 + len;
    }
    entries->push_back(std::move(entry));
    p += 46 + name_len + extra_len + comment_len;
  }
  return true;
}

bool ReadZipEntry(const fs::path& zip, const ZipFileEntry& entry, const ZipSink& sink,
                  std::string* error) {
  auto fail = [&](const std::string& why) {
    if (error) *error = entry.name + ": " + why;
    return false;
  };
  if (entry.encrypted) return fail("encrypted (password-protected zip)");
  if (entry.method != 0 && entry.method != 8) {
    return fail("compressed in a way not supported (method " + std::to_string(entry.method) +
                "): unpack the zip first");
  }
  std::ifstream in(zip, std::ios::binary);
  uint8_t local[30];
  if (!ReadAt(in, entry.local_header, local, 30) || Le32(local) != 0x04034B50) {
    return fail("damaged zip");
  }
  const uint64_t data = entry.local_header + 30 + Le16(local + 26) + Le16(local + 28);

  uint32_t crc = 0;
  uint64_t produced = 0;
  bool stopped = false;
  const ZipSink counting = [&](const uint8_t* bytes, size_t size) {
    crc = Crc32(bytes, size, crc);
    produced += size;
    if (!sink(bytes, size)) {
      stopped = true;
      return false;
    }
    return true;
  };
  if (entry.method == 0) {
    in.clear();
    in.seekg(std::streamoff(data));
    std::vector<uint8_t> buffer(4 << 20);
    for (uint64_t left = entry.size; left > 0;) {
      const size_t want = size_t(std::min<uint64_t>(buffer.size(), left));
      if (!in.read(reinterpret_cast<char*>(buffer.data()), std::streamsize(want))) {
        return fail("the zip ends early (incomplete download?)");
      }
      left -= want;
      if (!counting(buffer.data(), want)) return true;
    }
  } else {
    auto inflater = std::make_unique<Inflater>(in, data, entry.compressed);
    std::string why;
    const int result = inflater->Run(counting, &why);
    if (result < 0) return fail(why);
    if (result == 0 || stopped) return true;
  }
  if (produced != entry.size || crc != entry.crc) {
    return fail("damaged in the zip (its checksum doesn't match)");
  }
  return true;
}

}  // namespace asura::ui
