#include "backup.h"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <ctime>
#include <fstream>
#include <vector>

#include "report_bundle.h"
#include "zip_reader.h"

namespace asura::ui {
namespace fs = std::filesystem;
namespace {

constexpr uint64_t kDeflateUpTo = 1 << 20;  // larger files go in stored
constexpr uint32_t kMax32 = 0xFFFFFFFFu;

std::string Utf8(const fs::path& path) {
  const auto text = path.generic_u8string();
  return std::string(text.begin(), text.end());
}

fs::path FromUtf8(const std::string& text) {
  return fs::path(std::u8string(text.begin(), text.end()));
}

bool IsHex16(const std::string& name) {
  return name.size() == 16 && std::all_of(name.begin(), name.end(), [](char c) {
           return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'F') || (c >= 'a' && c <= 'f');
         });
}

// Which part a top-level entry of the Files folder belongs to (logs, traces,
// reports and the rest: none).
int FilesPart(const std::string& top) {
  if (top == "cache") return kBackupCache;
  if (top == "0000000000000000") return kBackupDlc;
  if (top == "save_slots" || IsHex16(top)) return kBackupSaves;
  return -1;
}

// Which part a name inside a backup zip belongs to.
int EntryPart(const std::string& name) {
  if (name == "launcher.cfg") return kBackupSettings;
  if (name.rfind("game/", 0) == 0) return kBackupGame;
  if (name.rfind("files/", 0) == 0) {
    const size_t slash = name.find('/', 6);
    if (slash == std::string::npos) return -1;
    return FilesPart(name.substr(6, slash - 6));
  }
  return -1;
}

struct Item {
  std::string name;  // inside the zip
  fs::path file;
  uint64_t size = 0;
};

// Every file under `root`, named prefix + its relative path.
void Collect(const fs::path& root, const std::string& prefix, std::vector<Item>* items) {
  std::error_code ec;
  if (!fs::is_directory(root, ec)) return;
  for (auto it = fs::recursive_directory_iterator(root, fs::directory_options::skip_permission_denied, ec);
       !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
    std::error_code e;
    if (!it->is_regular_file(e)) continue;
    const uint64_t size = it->file_size(e);
    if (e) continue;
    items->push_back({prefix + Utf8(fs::relative(it->path(), root, e)), it->path(), size});
  }
}

// The files of each chosen part.
std::vector<Item> Gather(const BackupParts& parts, const fs::path& files_dir,
                         const fs::path& game_dir) {
  std::vector<Item> items;
  std::error_code ec;
  if (!files_dir.empty() && fs::is_directory(files_dir, ec)) {
    for (const auto& entry : fs::directory_iterator(files_dir, ec)) {
      const std::string top = Utf8(entry.path().filename());
      const int part = FilesPart(top);
      if (part < 0 || !parts.on[part]) continue;
      std::error_code e;
      if (!entry.is_directory(e)) continue;
      Collect(entry.path(), "files/" + top + "/", &items);
    }
  }
  if (parts.on[kBackupGame] && !game_dir.empty()) Collect(game_dir, "game/", &items);
  return items;
}

void Put16(std::vector<uint8_t>& out, uint32_t v) {
  out.push_back(uint8_t(v));
  out.push_back(uint8_t(v >> 8));
}
void Put32(std::vector<uint8_t>& out, uint32_t v) {
  Put16(out, v & 0xFFFF);
  Put16(out, v >> 16);
}
void Put64(std::vector<uint8_t>& out, uint64_t v) {
  Put32(out, uint32_t(v));
  Put32(out, uint32_t(v >> 32));
}

void DosTime(fs::file_time_type when, uint16_t* time, uint16_t* date) {
  const auto system = std::chrono::time_point_cast<std::chrono::system_clock::duration>(
      when - fs::file_time_type::clock::now() + std::chrono::system_clock::now());
  const std::time_t t = std::chrono::system_clock::to_time_t(system);
  const std::tm* tm = std::localtime(&t);
  if (!tm || tm->tm_year < 80) {
    *time = 0;
    *date = (1 << 5) | 1;
    return;
  }
  *time = uint16_t((tm->tm_hour << 11) | (tm->tm_min << 5) | (tm->tm_sec / 2));
  *date = uint16_t(((tm->tm_year - 80) << 9) | ((tm->tm_mon + 1) << 5) | tm->tm_mday);
}

class ZipWriter {
 public:
  explicit ZipWriter(const fs::path& path) : out_(path, std::ios::binary | std::ios::trunc) {}
  bool ok() const { return bool(out_); }

  // A file made here (or read whole): deflated when that is smaller.
  bool AddBytes(const std::string& name, const std::vector<uint8_t>& data, fs::file_time_type when) {
    Entry e = Begin(name, when);
    e.crc = Crc32(data.data(), data.size());
    e.size = data.size();
    std::vector<uint8_t> packed = Deflate(data.data(), data.size());
    const std::vector<uint8_t>* body = &packed;
    e.method = 8;
    if (packed.size() >= data.size()) {
      body = &data;
      e.method = 0;
    }
    e.compressed = body->size();
    WriteLocal(e);
    out_.write(reinterpret_cast<const char*>(body->data()), std::streamsize(body->size()));
    offset_ += body->size();
    entries_.push_back(e);
    return bool(out_);
  }

  // A file from disk, stored, a piece at a time; its CRC goes into the local
  // header afterwards. False when it can't be read (or changed size) or the
  // zip can't be written (*write_failed).
  bool AddStored(const Item& item, BackupProgress* progress, bool* write_failed) {
    std::ifstream in(item.file, std::ios::binary);
    if (!in) return false;
    std::error_code ec;
    auto when = fs::last_write_time(item.file, ec);
    if (ec) when = fs::file_time_type::clock::now();
    Entry e = Begin(item.name, when);
    e.size = e.compressed = item.size;
    e.method = 0;
    const uint64_t header_at = offset_;
    WriteLocal(e);
    std::vector<char> buffer(4 << 20);
    uint64_t left = item.size;
    uint32_t crc = 0;
    while (left > 0) {
      if (progress && progress->cancel) {
        *write_failed = true;
        return false;
      }
      const size_t want = size_t(std::min<uint64_t>(buffer.size(), left));
      if (!in.read(buffer.data(), std::streamsize(want))) {
        *write_failed = true;  // half an entry is in the zip already
        return false;
      }
      crc = Crc32(reinterpret_cast<const uint8_t*>(buffer.data()), want, crc);
      out_.write(buffer.data(), std::streamsize(want));
      if (!out_) {
        *write_failed = true;
        return false;
      }
      left -= want;
      offset_ += want;
      if (progress) progress->done_bytes += want;
    }
    e.crc = crc;
    out_.seekp(std::streamoff(header_at + 14));
    std::vector<uint8_t> v;
    Put32(v, crc);
    out_.write(reinterpret_cast<const char*>(v.data()), 4);
    out_.seekp(0, std::ios::end);
    entries_.push_back(e);
    if (!out_) *write_failed = true;
    return bool(out_);
  }

  bool Finish() {
    const uint64_t central_at = offset_;
    std::vector<uint8_t> central;
    for (const Entry& e : entries_) {
      const bool big_size = e.size >= kMax32, big_comp = e.compressed >= kMax32,
                 big_offset = e.offset >= kMax32;
      std::vector<uint8_t> extra;
      if (big_size || big_comp || big_offset) {
        std::vector<uint8_t> values;
        if (big_size) Put64(values, e.size);
        if (big_comp) Put64(values, e.compressed);
        if (big_offset) Put64(values, e.offset);
        Put16(extra, 0x0001);
        Put16(extra, uint32_t(values.size()));
        extra.insert(extra.end(), values.begin(), values.end());
      }
      const uint16_t version = extra.empty() ? 20 : 45;
      Put32(central, 0x02014B50);
      Put16(central, version);  // made by
      Put16(central, version);
      Put16(central, 0x0800);   // UTF-8 names
      Put16(central, e.method);
      Put16(central, e.time);
      Put16(central, e.date);
      Put32(central, e.crc);
      Put32(central, big_comp ? kMax32 : uint32_t(e.compressed));
      Put32(central, big_size ? kMax32 : uint32_t(e.size));
      Put16(central, uint32_t(e.name.size()));
      Put16(central, uint32_t(extra.size()));
      Put16(central, 0);  // comment
      Put16(central, 0);  // disk
      Put16(central, 0);  // internal attributes
      Put32(central, 0);  // external attributes
      Put32(central, big_offset ? kMax32 : uint32_t(e.offset));
      central.insert(central.end(), e.name.begin(), e.name.end());
      central.insert(central.end(), extra.begin(), extra.end());
    }
    out_.write(reinterpret_cast<const char*>(central.data()), std::streamsize(central.size()));
    const uint64_t central_size = central.size();
    const uint64_t count = entries_.size();
    const bool zip64 = count >= 0xFFFF || central_size >= kMax32 || central_at >= kMax32;
    std::vector<uint8_t> end;
    if (zip64) {
      const uint64_t end64_at = central_at + central_size;
      Put32(end, 0x06064B50);
      Put64(end, 44);
      Put16(end, 45);
      Put16(end, 45);
      Put32(end, 0);
      Put32(end, 0);
      Put64(end, count);
      Put64(end, count);
      Put64(end, central_size);
      Put64(end, central_at);
      Put32(end, 0x07064B50);
      Put32(end, 0);
      Put64(end, end64_at);
      Put32(end, 1);
    }
    Put32(end, 0x06054B50);
    Put16(end, 0);
    Put16(end, 0);
    Put16(end, zip64 ? 0xFFFF : uint32_t(count));
    Put16(end, zip64 ? 0xFFFF : uint32_t(count));
    Put32(end, zip64 ? kMax32 : uint32_t(central_size));
    Put32(end, zip64 ? kMax32 : uint32_t(central_at));
    Put16(end, 0);
    out_.write(reinterpret_cast<const char*>(end.data()), std::streamsize(end.size()));
    out_.close();
    return bool(out_);
  }

 private:
  struct Entry {
    std::string name;
    uint64_t offset = 0, size = 0, compressed = 0;
    uint32_t crc = 0;
    uint16_t method = 0, time = 0, date = 0;
  };

  Entry Begin(const std::string& name, fs::file_time_type when) {
    Entry e;
    e.name = name;
    e.offset = offset_;
    DosTime(when, &e.time, &e.date);
    return e;
  }

  void WriteLocal(const Entry& e) {
    const bool big = e.size >= kMax32 || e.compressed >= kMax32;
    std::vector<uint8_t> local;
    Put32(local, 0x04034B50);
    Put16(local, big ? 45 : 20);
    Put16(local, 0x0800);
    Put16(local, e.method);
    Put16(local, e.time);
    Put16(local, e.date);
    Put32(local, e.crc);  // stored from disk: written over once read
    Put32(local, big ? kMax32 : uint32_t(e.compressed));
    Put32(local, big ? kMax32 : uint32_t(e.size));
    Put16(local, uint32_t(e.name.size()));
    Put16(local, big ? 20 : 0);
    local.insert(local.end(), e.name.begin(), e.name.end());
    if (big) {
      Put16(local, 0x0001);
      Put16(local, 16);
      Put64(local, e.size);
      Put64(local, e.compressed);
    }
    out_.write(reinterpret_cast<const char*>(local.data()), std::streamsize(local.size()));
    offset_ += local.size();
  }

  std::ofstream out_;
  uint64_t offset_ = 0;
  std::vector<Entry> entries_;
};

void SetCurrent(BackupProgress* progress, const std::string& name) {
  if (!progress) return;
  std::lock_guard<std::mutex> lock(progress->mutex);
  progress->current = name;
}

// A name from the zip as a path under `root`, or empty if it would land
// outside it (absolute, "..").
fs::path SafeJoin(const fs::path& root, const std::string& relative) {
  const fs::path rel = FromUtf8(relative);
  if (rel.empty() || rel.is_absolute() || rel.has_root_name()) return {};
  for (const auto& part : rel) {
    if (part == ".." || part == ".") return {};
  }
  return root / rel;
}

}  // namespace

BackupSizes MeasureBackup(const fs::path& files_dir, const fs::path& game_dir,
                          size_t settings_size) {
  BackupSizes sizes;
  sizes.bytes[kBackupSettings] = settings_size;
  sizes.files[kBackupSettings] = 1;
  BackupParts all;
  for (const Item& item : Gather(all, files_dir, game_dir)) {
    const int part = EntryPart(item.name);
    if (part < 0) continue;
    sizes.bytes[part] += item.size;
    sizes.files[part] += 1;
  }
  return sizes;
}

bool WriteBackup(const fs::path& zip, const BackupParts& parts, const std::string& settings_text,
                 const fs::path& files_dir, const fs::path& game_dir, BackupProgress* progress,
                 std::string* error) {
  std::error_code ec;
  // The zip mustn't end up inside what it copies.
  const std::vector<Item> items = [&] {
    std::vector<Item> all = Gather(parts, files_dir, game_dir);
    const fs::path partial = zip.string() + ".part";
    std::erase_if(all, [&](const Item& item) {
      std::error_code e;
      return fs::equivalent(item.file, zip, e) || fs::equivalent(item.file, partial, e);
    });
    return all;
  }();
  uint64_t total = parts.on[kBackupSettings] ? settings_text.size() : 0;
  for (const Item& item : items) total += item.size;
  if (progress) {
    progress->total_bytes = total;
    progress->done_bytes = 0;
  }
  if (!zip.parent_path().empty()) fs::create_directories(zip.parent_path(), ec);
  const fs::path partial = zip.string() + ".part";
  auto fail = [&](const std::string& why) {
    if (error) *error = why;
    fs::remove(partial, ec);
    return false;
  };
  ZipWriter writer(partial);
  if (!writer.ok()) return fail("can't write " + Utf8(partial));
  const auto now = fs::file_time_type::clock::now();
  if (parts.on[kBackupSettings]) {
    SetCurrent(progress, "launcher.cfg");
    if (!writer.AddBytes("launcher.cfg", {settings_text.begin(), settings_text.end()}, now)) {
      return fail("can't write " + Utf8(partial));
    }
    if (progress) progress->done_bytes += settings_text.size();
  }
  for (const Item& item : items) {
    if (progress && progress->cancel) return fail("cancelled");
    SetCurrent(progress, item.name);
    if (item.size <= kDeflateUpTo) {
      std::ifstream in(item.file, std::ios::binary);
      if (!in) return fail("can't read " + Utf8(item.file));
      std::vector<uint8_t> data((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
      auto when = fs::last_write_time(item.file, ec);
      if (ec) when = now;
      if (!writer.AddBytes(item.name, data, when)) return fail("can't write " + Utf8(partial));
      if (progress) progress->done_bytes += item.size;
    } else {
      bool write_failed = false;
      if (!writer.AddStored(item, progress, &write_failed)) {
        if (progress && progress->cancel) return fail("cancelled");
        return fail((write_failed ? "can't copy " : "can't read ") + Utf8(item.file));
      }
    }
  }
  if (!writer.Finish()) return fail("can't write " + Utf8(partial));
  fs::remove(zip, ec);
  fs::rename(partial, zip, ec);
  if (ec) return fail(ec.message());
  return true;
}

bool ReadBackupParts(const fs::path& zip, BackupParts* present, BackupSizes* sizes,
                     std::string* error) {
  for (bool& b : present->on) b = false;
  if (sizes) *sizes = {};
  std::vector<ZipFileEntry> entries;
  if (!ListZip(zip, &entries, error)) return false;
  bool any = false;
  for (const auto& entry : entries) {
    if (entry.directory()) continue;
    const int part = EntryPart(entry.name);
    if (part < 0) continue;
    present->on[part] = true;
    if (sizes) {
      sizes->bytes[part] += entry.size;
      sizes->files[part] += 1;
    }
    any = true;
  }
  if (!any && error) *error = "not a backup";
  return any;
}

bool RestoreBackup(const fs::path& zip, const BackupParts& parts, const fs::path& files_dir,
                   const fs::path& game_dir, const fs::path& settings_out,
                   BackupProgress* progress, std::string* error) {
  std::vector<ZipFileEntry> entries;
  if (!ListZip(zip, &entries, error)) return false;
  struct Job {
    const ZipFileEntry* entry;
    fs::path out;
  };
  std::vector<Job> jobs;
  uint64_t total = 0;
  for (const auto& entry : entries) {
    if (entry.directory()) continue;
    const int part = EntryPart(entry.name);
    if (part < 0 || !parts.on[part]) continue;
    fs::path out;
    if (part == kBackupSettings) {
      out = settings_out;
    } else if (part == kBackupGame) {
      out = game_dir.empty() ? fs::path() : SafeJoin(game_dir, entry.name.substr(5));
    } else {
      out = files_dir.empty() ? fs::path() : SafeJoin(files_dir, entry.name.substr(6));
    }
    if (out.empty()) continue;
    jobs.push_back({&entry, out});
    total += entry.size;
  }
  if (progress) {
    progress->total_bytes = total;
    progress->done_bytes = 0;
  }
  for (const Job& job : jobs) {
    if (progress && progress->cancel) {
      if (error) *error = "cancelled";
      return false;
    }
    SetCurrent(progress, job.entry->name);
    std::error_code ec;
    fs::create_directories(job.out.parent_path(), ec);
    // Through .part: a file cut short never replaces a good one.
    const fs::path partial = job.out.string() + ".part";
    bool write_ok = true;
    {
      std::ofstream out(partial, std::ios::binary | std::ios::trunc);
      if (!out) {
        if (error) *error = "can't write " + Utf8(job.out);
        return false;
      }
      std::string why;
      const bool read_ok = ReadZipEntry(zip, *job.entry, [&](const uint8_t* data, size_t size) {
        out.write(reinterpret_cast<const char*>(data), std::streamsize(size));
        if (progress) progress->done_bytes += size;
        if (!out) write_ok = false;
        return write_ok && !(progress && progress->cancel);
      }, &why);
      out.close();
      if (!out) write_ok = false;
      if (!read_ok || !write_ok || (progress && progress->cancel)) {
        fs::remove(partial, ec);
        if (error) {
          *error = progress && progress->cancel ? std::string("cancelled")
                   : !read_ok                   ? why
                                                : "can't write " + Utf8(job.out);
        }
        return false;
      }
    }
    fs::remove(job.out, ec);
    fs::rename(partial, job.out, ec);
    if (ec) {
      if (error) *error = Utf8(job.out) + ": " + ec.message();
      return false;
    }
  }
  return true;
}

}  // namespace asura::ui
