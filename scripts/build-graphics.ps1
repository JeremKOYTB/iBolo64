# SPDX-License-Identifier: GPL-3.0-or-later
#
# Builds the graphics library and its shader compiler from _deps/src/reims-vgpu with the Rust
# compiler under _deps/. scripts/build.ps1 takes them from _build/reims.
# Run it through a short path: some tools stop at 260 characters.
param([string]$Root = (Split-Path -Parent $PSScriptRoot), [string]$Target = (Join-Path $Root '_build\reims'))
$ErrorActionPreference = 'Stop'
$bins = foreach ($pattern in '_deps\rust\bin', '_deps\llvm-mingw\*\bin', '_deps\cmake\*\bin', '_deps\ninja', '_deps\mingit\cmd') {
  Get-Item (Join-Path $Root $pattern) | Select-Object -First 1 -ExpandProperty FullName
}
$env:Path = ($bins -join ';') + ';' + $env:Path
$env:CARGO_HOME = Join-Path $Root '_deps\cargo'
$env:CARGO_TARGET_DIR = $Target
$env:CC = 'clang'; $env:CXX = 'clang++'; $env:AR = 'llvm-ar'
$env:CMAKE_GENERATOR = 'Ninja'
$env:CARGO_TARGET_X86_64_PC_WINDOWS_GNULLVM_LINKER = 'clang'

# Keep local paths out of the binaries, however they are spelled.
$folder = Get-Item -LiteralPath $Root
$real = if ($folder.Target) { @($folder.Target)[0] } else { $folder.FullName }
$places = @($Root, $real) | Select-Object -Unique
$split = [string][char]0x1F
$env:CARGO_ENCODED_RUSTFLAGS = ($places | ForEach-Object { "--remap-path-prefix=$_=." }) -join $split
$maps = foreach ($place in $places) { "-ffile-prefix-map=$place=."; "-ffile-prefix-map=$($place -replace '\\', '/')=." }
$env:CFLAGS = $env:CXXFLAGS = $maps -join ' '
$env:CARGO_PROFILE_RELEASE_STRIP = 'debuginfo'

Set-Location (Join-Path $Root '_deps\src\reims-vgpu')
$ErrorActionPreference = 'Continue'  # cargo reports its progress as errors
& cargo rustc --release --locked -p reims-vgpu-c --lib --crate-type cdylib --no-default-features --features vulkan
if ($LASTEXITCODE) { exit $LASTEXITCODE }
& cargo build --release --locked -p reims-vgpu-c -p reims-vgpu-vulkan --no-default-features --features reims-vgpu-c/vulkan --bin reims-vgpu-compile
exit $LASTEXITCODE
