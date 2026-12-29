# SPDX-License-Identifier: GPL-3.0-or-later
#
# Builds upstream iDroid's tools/fwprep, which unpacks and prepares the firmware, for
# Windows into _build/fwprep/fwprep.exe. Its sources stay as they are but for small patches
# and the imports of os, path/filepath, syscall and unix, which src/fwprep replaces.
#
#   scripts/build-fwprep.ps1 [-Idroid DIRECTORY] [-GoRoot DIRECTORY] [-Clang DIRECTORY] [-Git FILE] [-Test]
param([string]$Idroid, [string]$GoRoot, [string]$Clang, [string]$Git, [switch]$Test)
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
if (-not $Idroid) { $Idroid = "$root\_deps\src\idroid" }
if (-not $GoRoot) { $GoRoot = "$root\_deps\go-toolchain\go" }
if (-not $Clang) { $Clang = "$root\_deps\llvm-mingw\*\bin" }
if (-not $Git) { $Git = "$root\_deps\mingit\cmd\git.exe" }
$source = (Resolve-Path "$Idroid\tools\fwprep").Path
$port = "$root\src\fwprep"
$patches = "$root\third_party\idroid\patches"
$work = "$root\_build\fwprep"
$env:GOROOT = (Resolve-Path $GoRoot).Path
$env:GOPATH = "$root\_deps\gopath"
$env:GOCACHE = "$root\_build\gocache"
$env:GOENV = 'off'; $env:GOTOOLCHAIN = 'local'; $env:GOTELEMETRY = 'off'
$env:CGO_ENABLED = '1'; $env:CC = 'clang'
$env:PATH = "$((Resolve-Path $Clang).Path);$env:PATH"
$go = "$env:GOROOT\bin\go.exe"

function Assert-Success([string]$What) { if ($LASTEXITCODE -ne 0) { throw "$What failed" } }

foreach ($d in "$work\apfs", "$work\fwprep") { if (Test-Path $d) { Remove-Item -Recurse -Force $d } }
New-Item -ItemType Directory -Force "$work\fwprep" | Out-Null

Push-Location $source
try {
  & $go mod download; Assert-Success 'go mod download'
  $apfs = & $go list -m -f '{{.Dir}}' github.com/blacktop/go-apfs; Assert-Success 'go list'
} finally { Pop-Location }
Copy-Item -Recurse $apfs "$work\apfs"
Get-ChildItem -Recurse -File "$work\apfs" | ForEach-Object { $_.IsReadOnly = $false }
Get-ChildItem $source -File | Where-Object {
  $_.Extension -in '.go', '.mod', '.sum' -and $_.Name -notlike '*_test.go' -and $_.Name -notin 'macapps.go', 'localfd.go'
} | Copy-Item -Destination "$work\fwprep"
Copy-Item -Recurse "$source\aea", "$source\lzraven" "$work\fwprep"

# Each gets a repository of its own: git apply skips what lies outside the one it finds.
Push-Location "$work\apfs"
try {
  & $Git init -q --template= .; Assert-Success 'git init'
  foreach ($patch in "$source\go-apfs.patch", "$source\go-apfs-owner.patch", "$source\go-apfs-meta.patch", "$patches\go-apfs.patch") {
    & $Git -c core.autocrlf=false apply --unidiff-zero --whitespace=nowarn $patch; Assert-Success "applying $patch"
  }
} finally { Pop-Location }
Push-Location "$work\fwprep"
try {
  & $Git init -q --template= .; Assert-Success 'git init'
  & $Git -c core.autocrlf=false apply --whitespace=nowarn "$patches\fwprep.patch"; Assert-Success 'applying fwprep.patch'
  $imports = @{
    'os' = 'os "idroid/tools/fwprep/hostos"'
    'path/filepath' = 'filepath "idroid/tools/fwprep/hostpath"'
    'syscall' = 'syscall "idroid/tools/fwprep/hostsyscall"'
    'golang.org/x/sys/unix' = 'unix "idroid/tools/fwprep/hostunix"'
  }
  Copy-Item "$port\*app.go", "$port\*app_test.go" .
  foreach ($file in Get-ChildItem -Filter *.go) {
    $text = [IO.File]::ReadAllText($file.FullName)
    foreach ($name in $imports.Keys) { $text = $text.Replace("`n`t`"$name`"`n", "`n`t$($imports[$name])`n") }
    [IO.File]::WriteAllText($file.FullName, $text)
  }
  Copy-Item -Recurse "$port\hostos", "$port\hostpath", "$port\hostunix", "$port\hostsyscall", "$port\unsupported.go" .
  & $go mod edit '-replace=github.com/blacktop/go-apfs=../apfs'; Assert-Success 'go mod edit'
  # Without debugging information, which names local paths.
  & $go build -mod=mod -trimpath "-ldflags=-s -w -extldflags=-Wl,-s" -o "$work\fwprep.exe" .; Assert-Success 'go build'
  if ($Test) { & $go test -mod=mod -run InstallApp .; Assert-Success 'go test'; & $go test -mod=mod ./hostos/ ./aea/ ./lzraven/; Assert-Success 'go test' }
} finally { Pop-Location }
Write-Host 'built _build\fwprep\fwprep.exe'
