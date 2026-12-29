# SPDX-License-Identifier: GPL-3.0-or-later
#
# Builds the project and runs its tests with the toolchain under _deps/.
# Run it through a short path: some tools stop at 260 characters.
param(
  [string]$Root = (Split-Path -Parent $PSScriptRoot),
  [string]$Boost = (Join-Path $Root '_deps/src/boost'),
  [string]$Dynarmic = (Join-Path $Root 'third_party/dynarmic'),
  [string]$Idroid = (Join-Path $Root 'third_party/idroid'),
  [string]$Build = (Join-Path $Root '_build/main'),
  [switch]$NoTest
)
$ErrorActionPreference = 'Stop'

$bins = foreach ($pattern in '_deps/llvm-mingw/*/bin', '_deps/cmake/*/bin', '_deps/ninja') {
  Get-Item (Join-Path $Root $pattern) | Select-Object -First 1 -ExpandProperty FullName
}
$env:Path = ($bins -join ';') + ';' + $env:Path

$slash = { param($p) $p -replace '\\', '/' }
# Keep local paths out of the binaries.
$flags = "-no-canonical-prefixes -ffile-prefix-map=$(& $slash $Root)=."

if (-not (Test-Path (Join-Path $build 'build.ninja'))) {
  & cmake -Wno-author -S $Root -B $build -G Ninja `
    '-DCMAKE_BUILD_TYPE=Release' '-DCMAKE_C_COMPILER=clang' '-DCMAKE_CXX_COMPILER=clang++' `
    "-DCMAKE_C_FLAGS=$flags" "-DCMAKE_CXX_FLAGS=$flags" "-DCMAKE_ASM_FLAGS=$flags" `
    '-DCMAKE_POLICY_DEFAULT_CMP0167=OLD' '-DCMAKE_POLICY_VERSION_MINIMUM=3.5' `
    "-DBoost_INCLUDE_DIR=$(& $slash $Boost)" "-DDYNARMIC_DIR=$(& $slash $Dynarmic)" `
    "-DIDROID_DIR=$(& $slash $Idroid)"
  if ($LASTEXITCODE) { exit $LASTEXITCODE }
}
& cmake --build $build --parallel
if ($LASTEXITCODE) { exit $LASTEXITCODE }
if (-not $NoTest) {
  & ctest --test-dir $build --output-on-failure --parallel 8 --timeout 60
  exit $LASTEXITCODE
}
