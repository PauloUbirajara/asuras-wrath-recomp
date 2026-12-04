// Downloadable content: the Xbox 360 add-on packages, installed where the
// SDK's content manager looks for them.
//
// The SDK lists marketplace content (type 00000002) as folders in
// <Files>/0000000000000000/<title id>/00000002/<package name>/ and mounts the
// one the game opens. A package from the console (or the zips of it) is one
// STFS file ("LIVE"/"PIRS"/"CON ") named like that folder; installing it
// extracts its files into the folder. The same layout as Xenia's content
// folder, so an extracted folder from there can be copied in as is.
//
// No symbolic link to another folder: the SDK skips linked entries, and
// Android's shared storage has none.
#pragma once

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace asura::ui {

constexpr uint32_t kGameTitleId = 0x43430817;

// The add-ons released for the game (Xbox LIVE Marketplace), by package name.
struct KnownDlc {
  const char* package;  // the file / folder name (42 characters)
  const char* name;     // the package's own display name
  const char* about;    // what it adds
};
const std::vector<KnownDlc>& KnownDlcs();

// <files>/0000000000000000/43430817/00000002: the installed packages.
std::filesystem::path DlcFolder(const std::filesystem::path& files);

enum class DlcState {
  kMissing,    // not in the DLC folder
  kPackage,    // the package file is there, not extracted yet
  kInstalled,  // extracted: the game loads it
  kEmpty,      // a folder with no files in it
};

struct DlcEntry {
  std::string package;       // folder / file name
  std::string name;          // display name
  std::string about;         // known add-ons only
  bool known = false;
  DlcState state = DlcState::kMissing;
  uint64_t bytes = 0;
  size_t files = 0;
  std::filesystem::path path;
};

// The known add-ons (in release order) and then any other package in the DLC
// folder.
std::vector<DlcEntry> ScanDlcs(const std::filesystem::path& files);

// What a file is: an Xbox 360 add-on package for this game (STFS, content
// type 00000002, our title id). On success, its display name.
bool ReadDlcPackageHeader(const std::filesystem::path& file, std::string* display_name,
                          std::string* error);

// Packages (files) found in `path`: the path itself when it is a package, or
// every package in a folder, its subfolders included (an unpacked zip holds
// 43430817/00000002/<package>), `depth` levels down. Folders that are
// already extracted packages (a folder named like a package with files in it)
// go to `folders`, and .zip files with a package anywhere in them (or another
// zip) to `zips`.
void FindDlcPackages(const std::filesystem::path& path, std::vector<std::filesystem::path>* files,
                     std::vector<std::filesystem::path>* folders,
                     std::vector<std::filesystem::path>* zips = nullptr, int depth = 4);

struct DlcProgress {
  std::atomic<uint64_t> done{0};
  std::atomic<uint64_t> total{0};
  std::atomic<bool> cancel{false};
};

// Installs one package file: extracts it into the DLC folder under its own
// name (a package file already in the DLC folder is replaced by its folder)
// and writes the content header the SDK reads (display name, license).
bool InstallDlcPackage(const std::filesystem::path& files, const std::filesystem::path& package,
                       DlcProgress* progress, std::string* error);

// Installs an extracted package folder: copies it into the DLC folder.
bool InstallDlcFolder(const std::filesystem::path& files, const std::filesystem::path& folder,
                      DlcProgress* progress, std::string* error);

// Installs the packages in a .zip, wherever they are in it (zips inside it
// too): each is unpacked to a temporary file beside the DLC folder, installed,
// and removed. `on_step` gets the name of what is being unpacked. Adds the
// number installed to *installed; false, with every problem in *error (one
// per line), if any failed or none was found.
bool InstallDlcZip(const std::filesystem::path& files, const std::filesystem::path& zip,
                   DlcProgress* progress, const std::function<void(const std::string&)>& on_step,
                   int* installed, std::string* error);

// When downloadable content was last added (the newest content header), or
// nullopt with none. Each add-on brings shaders of its own, so a shader
// cache older than this lacks them (those draws come out black).
std::optional<std::filesystem::file_time_type> LatestDlcInstall(const std::filesystem::path& files);

// The display names of the add-ons among these (FindDlcPackages' results)
// that are already added: package files and folders by name (or a package's
// own display name, for renamed ones), zips by the file names in them
// (zips inside them are not looked into).
std::vector<std::string> AlreadyAddedDlcs(const std::filesystem::path& files,
                                          const std::vector<std::filesystem::path>& packages,
                                          const std::vector<std::filesystem::path>& folders,
                                          const std::vector<std::filesystem::path>& zips);

// Removes an installed package (folder or file) and its header.
bool RemoveDlc(const std::filesystem::path& files, const std::string& package, std::string* error);

}  // namespace asura::ui
