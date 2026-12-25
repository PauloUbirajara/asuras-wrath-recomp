# Packages a Windows build for players: a .zip of the binaries.
#
#   tools\package.ps1                    package out\build\win-amd64-release
#   tools\package.ps1 -BuildDir D        package another build directory
#   tools\package.ps1 -Version V         name the file with V (default: the git
#                                        tag on HEAD without its "v", else the commit)
#   tools\package.ps1 -Clean             delete earlier packages in out\package first
#
# Writes out\package\asuras-wrath-recomp-<version>-windows-x86_64.zip plus
# SHA256SUMS.txt. The default build is tuned for your CPU (-march=native):
# build with .\build.ps1 -Portable first for a package to share.
param(
  [string]$BuildDir = "",
  [string]$Version = "",
  [switch]$Clean
)
$ErrorActionPreference = "Stop"
$RepoRoot = Split-Path -Parent $PSScriptRoot
if (-not $BuildDir) { $BuildDir = Join-Path $RepoRoot "out\build\win-amd64-release" }
$BuildDir = (Resolve-Path $BuildDir).Path

$Name = "asuras-wrath-recomp"
if (-not $Version) {
  $Version = (git -C $RepoRoot describe --tags --exact-match 2>$null)
  if ($Version) { $Version = $Version.TrimStart("v") }
  else { $Version = (git -C $RepoRoot rev-parse --short HEAD 2>$null) }
  if (-not $Version) { $Version = "dev" }
}
if (git -C $RepoRoot status --porcelain --untracked-files=no --ignore-submodules 2>$null) {
  Write-Host "[!] The checkout has uncommitted changes: the package is not exactly $Version."
}
$Out = Join-Path $RepoRoot "out\package"
if ($Clean -and (Test-Path $Out)) { Remove-Item -Recurse -Force $Out }
$Work = Join-Path $Out ".work"
$Stage = Join-Path $Work $Name
$Base = "$Name-$Version-windows-x86_64"
if (Test-Path $Work) { Remove-Item -Recurse -Force $Work }
New-Item -ItemType Directory -Force $Stage | Out-Null

try {
  if (-not (Test-Path (Join-Path $BuildDir "asura_wrath.exe"))) {
    throw "No build in $BuildDir (run .\build.ps1)"
  }
  if (Select-String -Quiet -SimpleMatch -- "-march=native" (Join-Path $BuildDir "CMakeCache.txt")) {
    Write-Host "[!] $BuildDir was built for your CPU (-march=native): the package may not"
    Write-Host "    run on other CPUs. Use .\build.ps1 -Portable for a package to share."
  }

  # --- Stage -------------------------------------------------------------------
  $Files = "asura_wrath.exe", "rexruntime.dll", "rexgpu-mantra.dll", "mantra_shadergen.exe",
           "dxcompiler.dll", "dxil.dll"
  foreach ($f in $Files) {
    $path = Join-Path $BuildDir $f
    if (-not (Test-Path $path)) { throw "Missing $path" }
    Copy-Item $path $Stage
  }
  # The SDK's own renderer (--gpu_plugin=xenos), and any other DLL the build
  # staged next to the executable (SDL3, the C++ runtime).
  Get-ChildItem $BuildDir -Filter *.dll | Where-Object { -not (Test-Path (Join-Path $Stage $_.Name)) } |
    ForEach-Object { Copy-Item $_.FullName $Stage }
  Copy-Item -Recurse (Join-Path $RepoRoot "assets") (Join-Path $Stage "assets")
  @"
Asura's Wrath Recompiled (Windows x86-64)

You need your own copy of the game, extracted (or drop the .iso on the
launcher window to extract it).

Start asura_wrath.exe. In the launcher:
  Game data > Folders  the game folder (the extracted folder, with default.xex),
                       or drop the .iso on the window to extract it
  Game data > Shaders  Build, once (about 10 minutes)
  Play

Needs Windows 10 or 11 (x64) and a Vulkan 1.3 driver (current AMD, NVIDIA or
Intel drivers).
If it says MSVCP140.dll or VCRUNTIME140.dll is missing, install the Microsoft
Visual C++ Redistributable (x64): https://aka.ms/vs/17/release/vc_redist.x64.exe
Files: everything the game makes (saves, shader and pipeline caches in cache\,
logs in logs\) goes in Documents\asura_wrath_recomp, or the folder chosen in
Game data > Folders > Files folder.
Skip the launcher with --launcher=false (e.g. --launcher=false --game_data_root=<folder>).
"@ | Set-Content -Encoding UTF8 (Join-Path $Stage "README.txt")

  # --- zip -----------------------------------------------------------------------
  $Zip = Join-Path $Out "$Base.zip"
  if (Test-Path $Zip) { Remove-Item $Zip }
  Compress-Archive -Path $Stage -DestinationPath $Zip
  $hash = (Get-FileHash -Algorithm SHA256 $Zip).Hash.ToLower()
  "$hash  $Base.zip" | Add-Content -Encoding ASCII (Join-Path $Out "SHA256SUMS.txt")
  Write-Host ("[+] $Zip ({0:N1} MB)" -f ((Get-Item $Zip).Length / 1MB))
}
finally {
  if (Test-Path $Work) { Remove-Item -Recurse -Force $Work }
}
