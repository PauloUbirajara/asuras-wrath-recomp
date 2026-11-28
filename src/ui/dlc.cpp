#include "ui/dlc.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdio>
#include <fstream>
#include <memory>
#include <queue>
#include <span>
#include <system_error>

#include <fmt/format.h>
#include <rex/filesystem.h>
#include <rex/filesystem/devices/stfs_container_device.h>
#include <rex/filesystem/entry.h>
#include <rex/filesystem/file.h>
#include <rex/logging.h>
#include <rex/string/utf8.h>
#include <rex/system/xam/content_manager.h>

namespace asura::ui {
namespace fs = std::filesystem;

namespace {

constexpr uint32_t kMarketplaceContent = 0x00000002;

// The STFS header: magic, then (big-endian) the content type, the title id and
// the display names (UTF-16BE, 0x100 bytes per language, English first).
constexpr size_t kHeaderRead = 0x1800;
constexpr size_t kContentTypeOffset = 0x344;
constexpr size_t kTitleIdOffset = 0x360;
constexpr size_t kDisplayNameOffset = 0x411;

uint32_t ReadBe32(const uint8_t* p) {
  return uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | p[3];
}

bool IsPackageName(const std::string& name) {
  if (name.size() != 42) return false;  // marketplace package names: 42 hex digits
  return std::all_of(name.begin(), name.end(), [](unsigned char c) { return std::isxdigit(c); });
}

fs::path HeaderPath(const fs::path& files, const std::string& package) {
  return files / "0000000000000000" / fmt::format("{:08X}", kGameTitleId) / "Headers" /
         fmt::format("{:08X}", kMarketplaceContent) / (package + ".header");
}

// The header the SDK reads for a package: its XCONTENT_AGGREGATE_DATA, then the
// license mask (all bits: a bought add-on).
bool WriteContentHeader(const fs::path& files, const std::string& package,
                        const std::string& display_name, std::string* error) {
  rex::system::xam::XCONTENT_AGGREGATE_DATA data{};
  data.device_id = 1;  // DummyDeviceId::HDD
  data.content_type = rex::system::XContentType(kMarketplaceContent);
  data.set_display_name(rex::string::to_utf16(display_name));
  data.set_file_name(package);
  data.xuid = 0;
  data.title_id = kGameTitleId;
  const uint32_t license = 0xFFFFFFFF;
  const fs::path path = HeaderPath(files, package);
  std::error_code ec;
  fs::create_directories(path.parent_path(), ec);
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  out.write(reinterpret_cast<const char*>(&data), sizeof(data));
  out.write(reinterpret_cast<const char*>(&license), sizeof(license));
  if (!out) {
    if (error) *error = "can't write " + path.string();
    return false;
  }
  return true;
}

// The display name kept in a package's header file, if any.
std::string HeaderDisplayName(const fs::path& files, const std::string& package) {
  std::ifstream in(HeaderPath(files, package), std::ios::binary);
  rex::system::xam::XCONTENT_AGGREGATE_DATA data{};
  if (!in.read(reinterpret_cast<char*>(&data), sizeof(data))) return {};
  return rex::string::to_utf8(data.display_name());
}

void Measure(const fs::path& folder, uint64_t* bytes, size_t* count) {
  std::error_code ec;
  for (fs::recursive_directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec)) {
    if (it->is_regular_file(ec)) {
      *bytes += it->file_size(ec);
      ++*count;
    }
  }
}

}  // namespace

const std::vector<KnownDlc>& KnownDlcs() {
  static const std::vector<KnownDlc> kList = {
      {"8A6811EC2255FE171FAF9E4372B23B1B0581E4CA43", "Episode 11.5",
       "An extra episode between Episodes 11 and 12."},
      {"E2AFB00ED67E4B55C63F8DA33C0F8783F88E29B843", "Episode 15.5",
       "An extra episode between Episodes 15 and 16."},
      {"78E95E38A274CA2033EB0517828152A3038C11C943", "Episode Pack: Part IV",
       "Episodes 19 to 22: the true ending."},
      {"981ED33639F0A6275BA34BDD2E3D276C16F94A6D43", "Lost Episode 1",
       "Asura vs. Ryu (Street Fighter)."},
      {"F56F8734F04D89EAB07E9003A7F48DE046DA57B743", "Lost Episode 2",
       "Asura vs. Akuma (Street Fighter)."},
  };
  return kList;
}

std::optional<fs::file_time_type> LatestDlcInstall(const fs::path& files) {
  std::optional<fs::file_time_type> latest;
  std::error_code ec;
  const fs::path headers = HeaderPath(files, "x").parent_path();
  for (auto it = fs::directory_iterator(headers, ec); !ec && it != fs::directory_iterator();
       it.increment(ec)) {
    const std::string name = it->path().stem().string();
    if (it->path().extension() != ".header" || !IsPackageName(name)) continue;
    std::error_code ec2;
    if (!fs::is_directory(DlcFolder(files) / name, ec2)) continue;  // not extracted
    const auto time = it->last_write_time(ec2);
    if (!ec2 && (!latest || time > *latest)) latest = time;
  }
  return latest;
}

fs::path DlcFolder(const fs::path& files) {
  return files / "0000000000000000" / fmt::format("{:08X}", kGameTitleId) /
         fmt::format("{:08X}", kMarketplaceContent);
}

std::vector<DlcEntry> ScanDlcs(const fs::path& files) {
  std::vector<DlcEntry> result;
  const fs::path folder = DlcFolder(files);
  std::error_code ec;
  auto fill = [&](DlcEntry& entry) {
    entry.path = folder / entry.package;
    if (fs::is_directory(entry.path, ec)) {
      Measure(entry.path, &entry.bytes, &entry.files);
      entry.state = entry.files ? DlcState::kInstalled : DlcState::kEmpty;
    } else if (fs::is_regular_file(entry.path, ec)) {
      entry.state = DlcState::kPackage;
      entry.bytes = fs::file_size(entry.path, ec);
    }
  };
  for (const KnownDlc& known : KnownDlcs()) {
    DlcEntry entry;
    entry.package = known.package;
    entry.name = known.name;
    entry.about = known.about;
    entry.known = true;
    fill(entry);
    result.push_back(std::move(entry));
  }
  // Anything else in the folder (another region's package, say).
  std::vector<DlcEntry> others;
  for (fs::directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec)) {
    const std::string name = it->path().filename().string();
    if (std::any_of(result.begin(), result.end(),
                    [&](const DlcEntry& e) { return e.package == name; })) {
      continue;
    }
    DlcEntry entry;
    entry.package = name;
    entry.name = HeaderDisplayName(files, name);
    if (entry.name.empty() && it->is_regular_file(ec)) {
      ReadDlcPackageHeader(it->path(), &entry.name, nullptr);
    }
    if (entry.name.empty()) entry.name = name;
    fill(entry);
    others.push_back(std::move(entry));
  }
  std::sort(others.begin(), others.end(),
            [](const DlcEntry& a, const DlcEntry& b) { return a.name < b.name; });
  result.insert(result.end(), others.begin(), others.end());
  return result;
}

bool ReadDlcPackageHeader(const fs::path& file, std::string* display_name, std::string* error) {
  auto fail = [&](const std::string& why) {
    if (error) *error = why;
    return false;
  };
  std::ifstream in(file, std::ios::binary);
  std::array<uint8_t, kHeaderRead> header{};
  if (!in.read(reinterpret_cast<char*>(header.data()), header.size())) {
    return fail("not an Xbox 360 package");
  }
  const std::string magic(reinterpret_cast<const char*>(header.data()), 4);
  if (magic != "LIVE" && magic != "PIRS" && magic != "CON ") {
    return fail("not an Xbox 360 package");
  }
  const uint32_t title = ReadBe32(&header[kTitleIdOffset]);
  if (title != kGameTitleId) return fail(fmt::format("a package for another game ({:08X})", title));
  const uint32_t type = ReadBe32(&header[kContentTypeOffset]);
  if (type != kMarketplaceContent) {
    return fail(type == 0x000B0000 ? "a title update, not an add-on (not needed: the "
                                     "recompiled game has its own fixes)"
                                   : fmt::format("not an add-on (content type {:08X})", type));
  }
  if (display_name) {
    std::u16string name;
    for (size_t i = kDisplayNameOffset; i + 1 < kDisplayNameOffset + 0x100; i += 2) {
      const char16_t c = char16_t(header[i] << 8 | header[i + 1]);
      if (!c) break;
      name.push_back(c);
    }
    *display_name = rex::string::to_utf8(name);
  }
  return true;
}

void FindDlcPackages(const fs::path& path, std::vector<fs::path>* files,
                     std::vector<fs::path>* folders, int depth) {
  std::error_code ec;
  if (fs::is_regular_file(path, ec)) {
    if (ReadDlcPackageHeader(path, nullptr, nullptr)) files->push_back(path);
    return;
  }
  if (!fs::is_directory(path, ec) || depth <= 0) return;
  // An extracted package: a package-named folder with files in it.
  if (IsPackageName(path.filename().string())) {
    uint64_t bytes = 0;
    size_t count = 0;
    Measure(path, &bytes, &count);
    if (count) {
      folders->push_back(path);
      return;
    }
  }
  std::vector<fs::path> children;
  for (fs::directory_iterator it(path, ec), end; !ec && it != end; it.increment(ec)) {
    children.push_back(it->path());
  }
  std::sort(children.begin(), children.end());
  for (const fs::path& child : children) {
    if (fs::is_directory(child, ec)) {
      FindDlcPackages(child, files, folders, depth - 1);
    } else if (fs::file_size(child, ec) >= kHeaderRead &&
               ReadDlcPackageHeader(child, nullptr, nullptr)) {
      files->push_back(child);
    }
  }
}

bool InstallDlcPackage(const fs::path& files, const fs::path& package, DlcProgress* progress,
                       std::string* error) {
  auto fail = [&](const std::string& why) {
    if (error) *error = why;
    REXLOG_WARN("DLC: {}: {}", package.string(), why);
    return false;
  };
  std::string display_name;
  if (!ReadDlcPackageHeader(package, &display_name, error)) return false;
  const std::string name = package.filename().string();
  if (!IsPackageName(name)) return fail("the package's file name was changed (it must be the "
                                        "42-character name it came with)");

  namespace vfs = rex::filesystem;
  auto device = std::make_unique<vfs::StfsContainerDevice>("", package);
  if (!device->Initialize()) return fail("can't read the package (damaged?)");

  // Into a temporary folder first, renamed when complete.
  const fs::path folder = DlcFolder(files);
  const fs::path partial = folder / (name + ".partial");
  const fs::path target = folder / name;
  std::error_code ec;
  fs::remove_all(partial, ec);
  fs::create_directories(partial, ec);
  if (ec) return fail("can't create " + partial.string() + ": " + ec.message());

  std::vector<vfs::Entry*> entries;
  std::queue<vfs::Entry*> queue;
  queue.push(device->ResolvePath("/"));
  uint64_t total = 0;
  while (!queue.empty()) {
    vfs::Entry* entry = queue.front();
    queue.pop();
    if (!entry) continue;
    for (auto& child : entry->children()) queue.push(child.get());
    entries.push_back(entry);
    if (!(entry->attributes() & vfs::kFileAttributeDirectory)) total += entry->size();
  }
  if (progress) progress->total = total;

  std::vector<uint8_t> buffer(8 << 20);
  uint64_t done = 0;
  for (vfs::Entry* entry : entries) {
    if (progress && progress->cancel) {
      fs::remove_all(partial, ec);
      return fail("cancelled");
    }
    std::string relative = entry->path();  // "DLCCOLLABO01\\CookedXbox360\\..."
    std::replace(relative.begin(), relative.end(), '\\', '/');
    while (!relative.empty() && relative.front() == '/') relative.erase(0, 1);
    const fs::path dest = partial / rex::to_path(relative);
    if (entry->attributes() & vfs::kFileAttributeDirectory) {
      fs::create_directories(dest, ec);
      continue;
    }
    fs::create_directories(dest.parent_path(), ec);
    vfs::File* in = nullptr;
    if (entry->Open(vfs::FileAccess::kFileReadData, &in) != rex::X_STATUS(0) || !in) {
      fs::remove_all(partial, ec);
      return fail("can't read " + entry->path() + " in the package");
    }
    std::FILE* out = rex::filesystem::OpenFile(dest, "wb");
    if (!out) {
      in->Destroy();
      fs::remove_all(partial, ec);
      return fail("can't write " + dest.string());
    }
    bool ok = true;
    for (size_t offset = 0; offset < entry->size();) {
      const size_t want = std::min(buffer.size(), size_t(entry->size() - offset));
      size_t got = 0;
      if (in->ReadSync(std::span<uint8_t>(buffer.data(), want), offset, &got) != rex::X_STATUS(0) ||
          got == 0 || std::fwrite(buffer.data(), 1, got, out) != got) {
        ok = false;
        break;
      }
      offset += got;
      done += got;
      if (progress) progress->done = done;
    }
    std::fclose(out);
    in->Destroy();
    if (!ok) {
      fs::remove_all(partial, ec);
      return fail("can't extract " + entry->path() + " (disk full, or a damaged package?)");
    }
  }
  device.reset();  // closes the package (it may be the file being replaced)

  // A package file of the same name in the DLC folder is the one installed.
  if (fs::is_regular_file(target, ec)) fs::remove(target, ec);
  fs::remove_all(target, ec);
  fs::rename(partial, target, ec);
  if (ec) {
    fs::remove_all(partial, ec);
    return fail("can't move the files into " + target.string() + ": " + ec.message());
  }
  if (!WriteContentHeader(files, name, display_name, error)) return false;
  REXLOG_INFO("DLC: installed {} ({}, {} bytes)", display_name, name, total);
  return true;
}

bool InstallDlcFolder(const fs::path& files, const fs::path& source, DlcProgress* progress,
                      std::string* error) {
  auto fail = [&](const std::string& why) {
    if (error) *error = why;
    REXLOG_WARN("DLC: {}: {}", source.string(), why);
    return false;
  };
  const std::string name = source.filename().string();
  if (!IsPackageName(name)) return fail("not a package folder (its name must be the package's)");
  const fs::path folder = DlcFolder(files);
  const fs::path target = folder / name;
  std::error_code ec;
  if (fs::equivalent(source, target, ec)) {
    // Already in place: only the header may be missing.
  } else {
    uint64_t total = 0;
    size_t count = 0;
    Measure(source, &total, &count);
    if (progress) progress->total = total;
    const fs::path partial = folder / (name + ".partial");
    fs::remove_all(partial, ec);
    fs::create_directories(partial, ec);
    uint64_t done = 0;
    for (fs::recursive_directory_iterator it(source, ec), end; !ec && it != end; it.increment(ec)) {
      if (progress && progress->cancel) {
        fs::remove_all(partial, ec);
        return fail("cancelled");
      }
      const fs::path dest = partial / fs::relative(it->path(), source, ec);
      if (it->is_directory(ec)) {
        fs::create_directories(dest, ec);
      } else if (it->is_regular_file(ec)) {
        fs::create_directories(dest.parent_path(), ec);
        const uint64_t size = it->file_size(ec);
        fs::copy_file(it->path(), dest, fs::copy_options::overwrite_existing, ec);
        if (ec) {
          const std::string why = ec.message();
          fs::remove_all(partial, ec);
          return fail("can't copy " + it->path().string() + ": " + why);
        }
        done += size;
        if (progress) progress->done = done;
      }
    }
    if (ec) {
      const std::string why = ec.message();
      fs::remove_all(partial, ec);
      return fail("can't read " + source.string() + ": " + why);
    }
    fs::remove_all(target, ec);
    fs::rename(partial, target, ec);
    if (ec) return fail("can't move the files into " + target.string() + ": " + ec.message());
  }
  std::string display_name;
  for (const KnownDlc& known : KnownDlcs()) {
    if (name == known.package) display_name = known.name;
  }
  if (display_name.empty()) display_name = name;
  if (!WriteContentHeader(files, name, display_name, error)) return false;
  REXLOG_INFO("DLC: installed {} from the folder {}", display_name, source.string());
  return true;
}

bool RemoveDlc(const fs::path& files, const std::string& package, std::string* error) {
  if (!IsPackageName(package)) {
    if (error) *error = "not a package";
    return false;
  }
  std::error_code ec;
  fs::remove_all(DlcFolder(files) / package, ec);
  if (ec) {
    if (error) *error = ec.message();
    return false;
  }
  fs::remove(HeaderPath(files, package), ec);
  return true;
}

}  // namespace asura::ui
