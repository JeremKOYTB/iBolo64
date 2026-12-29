# SPDX-License-Identifier: GPL-3.0-or-later
#
# Collects the licenses of everything built into the programs, dependencies of dependencies
# included. It lists them in third_party/licenses/THIRD_PARTY_LICENSES.txt, with each text once.
# The main ones are in README.md, too, by hand. _build/licenses gets what has to go with the programs
# wherever they are given away. -Check writes nothing and fails when the list is not up to date.
#
# The unpacking tool's Go modules are read from the built program, the graphics library's crates
# from cargo; the rest is third_party/ and the toolchains' runtime libraries. The script fails, and
# names the component, when a license is missing or is none of $known.
#
#   scripts/collect-licenses.ps1 [-Check] [-Out DIRECTORY] [-Reims DIRECTORY] [-Modules DIRECTORY] ...
param(
  [string]$Root = (Split-Path -Parent $PSScriptRoot),
  [string]$Out = (Join-Path $Root '_build\licenses'),
  [string]$Fwprep = (Join-Path $Root '_build\fwprep\fwprep.exe'),
  [string]$Idroid = (Join-Path $Root '_deps\src\idroid'),
  [string]$Reims = (Join-Path $Root '_deps\src\reims-vgpu'),
  [string]$Modules = (Join-Path $Root '_deps\gopath\pkg\mod'),
  [string]$GoRoot = (Join-Path $Root '_deps\go-toolchain\go'),
  [string]$Rust = (Join-Path $Root '_deps\rust'),
  [string]$CargoHome = (Join-Path $Root '_deps\cargo'),
  [string]$Boost = (Join-Path $Root '_deps\src\boost'),
  [string]$Mingw = (Join-Path $Root '_deps\llvm-mingw\*'),
  [string]$Inno = (Join-Path $Root '_deps\innosetup'),
  [switch]$Check
)
$ErrorActionPreference = 'Stop'

# Licenses whose code may be part of a program under GPL-3.0-or-later.
$known = '0BSD', 'Apache-2.0', 'BSD-2-Clause', 'BSD-3-Clause', 'BSL-1.0', 'GPL-2.0-or-later', 'GPL-3.0-or-later',
  'ISC', 'LGPL-3.0-or-later', 'MIT', 'MPL-2.0', 'Unicode-3.0', 'Unlicense', 'Zlib',
  'Apache-2.0 WITH LLVM-exception', 'Inno Setup License'
$licenseName = '^(UN)?LICEN[SC]E|^COPYING|^COPYRIGHT|^NOTICE|^PATENTS'
$sourceName = '\.(go|rs|c|cc|cpp|h|hpp|inc|s)$'
$notBuilt = '\\(tests?|testdata|docs?|examples?|bench(es|marks)?|tools|assets|\.github)\\'

$components = New-Object Collections.ArrayList
$texts = New-Object Collections.ArrayList   # each once, however many components have it
$numbers = @{}
$problems = New-Object Collections.ArrayList

function Add-Problem([string]$Text) { [void]$problems.Add($Text) }

function Get-Plain([string]$Text) { ($Text -replace '(?m)^[ \t]*(//+|/?\*+/?|#+|;+)', '' -replace '\s+', ' ').Trim() }

# The number of a text in the list.
function Add-Text([string]$Text) {
  $key = Get-Plain $Text
  if (-not $numbers.ContainsKey($key)) {
    [void]$texts.Add(($Text -replace "`r`n?", "`n").Trim("`n", ' '))
    $numbers[$key] = $texts.Count
  }
  $numbers[$key]
}

# The licenses that a text is of, by the words they are known by.
function Get-LicenseId([string]$Text) {
  $t = Get-Plain $Text
  if ($t -match 'Apache License') { 'Apache-2.0' }
  if ($t -match 'Mozilla Public License,? (Version|v\.) ?2\.0') { 'MPL-2.0' }
  elseif ($t -cmatch 'GNU (LESSER |AFFERO )?GENERAL PUBLIC LICENSE') { 'GNU license' }
  if ($t -match 'Permission is hereby granted, free of charge') { 'MIT' }
  if ($t -match 'free and unencumbered software') { 'Unlicense' }
  if ($t -match 'Permission to use, copy, modify, and(/or)? distribute') { 'ISC' }
  $t -split 'Redistribution and use in source and binary forms' | Select-Object -Skip 1 | ForEach-Object {
    if ($_ -match 'Neither the names? of|names? of .{3,80} may not be used') { 'BSD-3-Clause' } else { 'BSD-2-Clause' }
  } | Select-Object -Unique
}

function Test-License([string]$Name, [string]$Expression) {
  $ids = ($Expression -replace '/', ' OR ' -replace '[()]', ' ') -split '\s+(?:OR|AND)\s+|, |; parts ' | ForEach-Object { $_.Trim() } | Where-Object { $_ }
  if (-not $ids) { Add-Problem "${Name}: no license is named" }
  foreach ($id in $ids) { if ($known -cnotcontains $id) { Add-Problem "${Name}: license not known: $id" } }
}

# Copyright notices at the top of source files that the license files do not repeat: code of others
# that a component carries. Returns one text for each holder.
function Get-HeaderNotice([string]$Directory, [string]$Known) {
  $seen = @{}
  foreach ($file in Get-ChildItem $Directory -Recurse -File) {
    if ($file.Name -notmatch $sourceName -or $file.FullName.Substring($Directory.Length) -match $notBuilt) { continue }
    $lines = New-Object Collections.Generic.List[string]
    foreach ($line in [IO.File]::ReadLines($file.FullName)) {
      if ($line -notmatch '^\s*(//|/?\*|#|;|$)' -and -not ($lines.Count -and $lines[0] -match '^\s*/\*' -and ($lines -join ' ') -notmatch '\*/')) { break }
      $lines.Add($line)
      if ($lines.Count -ge 60) { break }
    }
    $header = $lines -join "`n"
    if ($header -notmatch 'copyright') { continue }
    foreach ($line in $lines) {
      # Years, and what follows the name, differ from file to file.
      if ($line -match 'copyright\s*(\(c\)|\xA9)?[\s,]*(19|20)\d\d[\d\s,-]*(?<who>.{3,})' -and
        ($who = ((Get-Plain $Matches.who) -replace '(?i)[.,\s]*(all rights reserved.*|\*/)?$', '')) -and
        $Known.IndexOf($who, [StringComparison]::OrdinalIgnoreCase) -lt 0 -and -not $seen.ContainsKey($who)) { $seen[$who] = $header }
    }
  }
  $seen.GetEnumerator() | Sort-Object Name | ForEach-Object Value | Select-Object -Unique
}

function Add-Component([string]$Group, [string]$Name, [string]$Version, [string]$Source, [string]$License,
  [string[]]$Files, [string]$Code) {
  if (-not $Files) { Add-Problem "${Name}: no license file"; return }
  $contents = @($Files | ForEach-Object { [IO.File]::ReadAllText($_) })
  if (-not $License) {
    $ids = @($contents | ForEach-Object { Get-LicenseId $_ } | Select-Object -Unique)
    $License = $ids -join ', '
  }
  Test-License $Name $License
  if ($Code) {
    foreach ($notice in Get-HeaderNotice $Code (Get-Plain ($contents -join "`n"))) {
      $contents += $notice
      $ids = @(Get-LicenseId $notice)
      if (-not $ids) { continue }
      Test-License "$Name (a source file)" ($ids -join ', ')
      foreach ($id in $ids) { if ($License -cnotmatch "(^|\W)$([regex]::Escape($id))(\W|$)") { $License += "; parts $id" } }
    }
  }
  $refs = @($contents | ForEach-Object { Add-Text $_ } | Select-Object -Unique)
  [void]$components.Add([pscustomobject]@{ Group = $Group; Name = $Name; Version = $Version; Source = $Source; License = $License; Texts = $refs })
}

function Get-LicenseFile([string]$Directory) {
  if (-not (Test-Path $Directory)) { return }
  Get-ChildItem $Directory -File | Where-Object { $_.Name -match $licenseName } | Sort-Object Name | ForEach-Object FullName
}

$readmes = 'README.md', 'docs\README.ja.md', 'docs\README.ko.md', 'docs\README.zh-Hans.md', 'docs\README.zh-Hant.md' | ForEach-Object { @{ Name = $_; Text = [IO.File]::ReadAllText((Join-Path $Root $_)) } }
function Assert-Noticed([string]$Word) {
  foreach ($readme in $readmes) {
    if ($readme.Text.IndexOf($Word, [StringComparison]::OrdinalIgnoreCase) -lt 0) { Add-Problem "${Word}: not in $($readme.Name)" }
  }
}

# In the repository. SPDX names of licenses whose text has no words that Get-LicenseId knows.
$here = 'ikernel and ibolo64'
$own = Join-Path $Root 'LICENSE'
$vendored = @{ dynarmic = '0BSD'; idroid = 'GPL-3.0-or-later' }
$origins = @{
  idroid = '648bf35baa69 (modified)', 'https://github.com/tiann/iDroid'
  dynarmic = 'a46601580d55 (modified)', 'https://github.com/azahar-emu/dynarmic'
  fmt = '7b273fbb541c', 'https://github.com/fmtlib/fmt'
  mcl = '5fc4beaf3310', 'https://github.com/azahar-emu/mcl'
  'robin-map' = '054ec5ad6744', 'https://github.com/Tessil/robin-map'
  xbyak = '8c0098b69f95', 'https://github.com/herumi/xbyak'
  zycore = '0b2432ced088', 'https://github.com/zyantific/zycore-c'
  zydis = 'bffbb610cfea', 'https://github.com/zyantific/zydis'
  'reims-vgpu' = 'e343e4c18365, modified', 'https://github.com/steelbrain/reims-vgpu'
  metal2vulkan = 'e57bd01c3643, modified', 'https://github.com/steelbrain/metal2vulkan'
}
function Get-Origin([string]$Name) {
  if ($origins.ContainsKey($Name)) { $origins[$Name] } else { Add-Problem "${Name}: its source is not named in collect-licenses.ps1"; '', '' }
}
foreach ($directory in Get-ChildItem (Join-Path $Root 'third_party') -Directory -Exclude licenses, reims-vgpu, metal2vulkan) {
  Assert-Noticed $directory.Name
  $version, $source = Get-Origin $directory.Name
  Add-Component $here $directory.Name $version $source $vendored[$directory.Name] (Get-LicenseFile $directory.FullName)
  $externals = Join-Path $directory.FullName 'externals'
  if (Test-Path $externals) {
    foreach ($external in Get-ChildItem $externals -Directory) {
      $version, $source = Get-Origin $external.Name
      Add-Component $here $external.Name $version $source '' (Get-LicenseFile $external.FullName) $external.FullName
    }
  }
}
Add-Component $here 'Boost headers' '6a85c3100499' 'https://github.com/azahar-emu/ext-boost' 'BSL-1.0' (Get-LicenseFile $Boost)

# The unpacking tool.
$tool = 'Firmware unpacking tool (fwprep)'
if (-not (Test-Path $Fwprep)) { throw "missing: $Fwprep (see scripts/build-fwprep.ps1)" }
$env:GOENV = 'off'; $env:GOTOOLCHAIN = 'local'; $env:GOTELEMETRY = 'off'
$information = & (Join-Path $GoRoot 'bin\go.exe') version -m $Fwprep
if ($LASTEXITCODE) { throw 'go version failed' }
$count = 0
foreach ($line in $information) {
  if ($line -notmatch '^\s+dep\s+(?<path>\S+)\s+(?<version>\S+)') { continue }
  $path = $Matches.path; $version = $Matches.version; ++$count
  # The module cache writes a capital letter as "!" and the small one.
  $escaped = [regex]::Replace($path, '[A-Z]', { param($m) '!' + $m.Value.ToLowerInvariant() })
  $directory = Join-Path $Modules "$($escaped.Replace('/', '\'))@$version"
  if (-not (Test-Path $directory)) { Add-Problem "${path}: its source is not in the module cache"; continue }
  Add-Component $tool $path $version "https://$path" '' (Get-LicenseFile $directory) (Resolve-Path $directory).Path
}
if (-not $count) { throw "no modules in $Fwprep" }

# Copied into the tool's own source: its files say from where.
$source = Join-Path $Idroid 'tools\fwprep'
$copied = @(
  @{ Name = 'blacktop/ipsw'; File = 'aea\aea.go'; Version = 'v3.1.758'; License = 'MIT'; Text = "$source\aea\LICENSE" }
  @{ Name = 'everettjf/carryseed'; File = 'aar.go'; Version = '4ad341d'; License = 'GPL-3.0-or-later'; Text = $own }
  @{ Name = 'GravityLinux/liblzraven-rs'; File = 'lzraven\lzraven.go'; Version = '72d9fe18'; License = 'GPL-2.0-or-later'; Text = $own }
)
foreach ($c in $copied) {
  $text = [IO.File]::ReadAllText("$source\$($c.File)")
  if (-not $text.Contains($c.Name) -or -not $text.Contains($c.Version)) { Add-Problem "$($c.Name): $($c.File) does not name it at $($c.Version) any more" }
  Add-Component $tool $c.Name $c.Version "https://github.com/$($c.Name)" $c.License $c.Text
}

# The graphics library and the shader compiler, with the features they are built with.
$graphics = 'Graphics library and shader compiler (reims_vgpu_c, reims-vgpu-compile)'
Assert-Noticed 'reims-vgpu'; Assert-Noticed 'metal2vulkan'
$env:CARGO_HOME = $CargoHome
$env:PATH = "$(Join-Path $Rust 'bin');$env:PATH"
Push-Location $Reims
try {
  $crates = & cargo tree --offline -p reims-vgpu-c -p reims-vgpu-vulkan --no-default-features `
    --features reims-vgpu-c/vulkan -e normal --target x86_64-pc-windows-gnullvm --prefix none --format '{p}|{l}|{r}'
  if ($LASTEXITCODE) { throw 'cargo tree failed' }
} finally { Pop-Location }
$crates = @($crates -replace ' \(\*\)$', '' | Where-Object { $_ } | Sort-Object -Unique)
if (-not $crates) { throw 'cargo names no crates' }
foreach ($crate in $crates) {
  $package, $license, $repository = $crate -split '\|'
  if ($package -notmatch '^(?<name>\S+) v(?<version>\S+)( \((?<at>[A-Za-z]:\\.*)\))?') { throw "not understood: $package" }
  $name = $Matches.name; $version = $Matches.version; $at = $Matches.at
  if ($at) {
    # Part of a workspace: the licenses may lie above the crate.
    $directory = $at
    while ($directory -and -not (Get-LicenseFile $directory)) { $directory = Split-Path $directory -Parent }
    $files = if ($directory) { @(Get-LicenseFile $directory) + $own } else { $null }
    $revision, $repository = Get-Origin ($name -replace '^(reims-vgpu|metal2vulkan)-.*', '$1')
    Add-Component $graphics $name "$version ($revision)" $repository $license $files $at
  } else {
    $directory = Get-Item (Join-Path $CargoHome "registry\src\*\$name-$version") -ErrorAction Ignore | Select-Object -First 1
    if (-not $directory) { Add-Problem "${name}: its source is not in cargo's registry"; continue }
    Add-Component $graphics $name $version $repository $license (Get-LicenseFile $directory.FullName) $directory.FullName
  }
}

# What the compilers put into every program.
$runtime = 'Runtime libraries of the compilers'
$mingwRoot = (Get-Item $Mingw | Select-Object -First 1).FullName
$mingwTexts = Join-Path $mingwRoot 'x86_64-w64-mingw32\share\mingw32'
Add-Component $runtime 'LLVM (libc++, libunwind, compiler-rt)' '' 'https://llvm.org' 'Apache-2.0 WITH LLVM-exception' "$mingwRoot\LICENSE.TXT"
# Its text is a list of notices, all of them free of conditions on programs but to be kept.
Add-Component $runtime 'MinGW-w64 runtime' '' 'https://www.mingw-w64.org' 'BSD-2-Clause' "$mingwTexts\COPYING.MinGW-w64-runtime.txt"
Add-Component $runtime 'winpthreads' '' 'https://www.mingw-w64.org' '' "$mingwTexts\COPYING.winpthreads.txt"
Add-Component $runtime 'Go standard library' ([IO.File]::ReadAllLines("$GoRoot\VERSION")[0]) 'https://go.dev' '' (Get-LicenseFile $GoRoot)
$rustTexts = Join-Path $Rust 'share\doc\rust\COPYRIGHT-library.html'
if (-not (Test-Path $rustTexts)) { Add-Problem 'Rust standard library: no license file' }

# Taken as iDroid built them, and the installer's own program.
$guest = 'Components that run in iOS, from iDroid v0.12.0'
$tree = 'https://github.com/tiann/iDroid/tree/v0.12.0'
Add-Component $guest 'idroid-installd' 'v0.12.0 (modified and signed again when it is put into iOS)' "$tree/guest/installer" 'GPL-3.0-or-later' $own
Add-Component $guest 'ISP.mediacapture' 'v0.12.0' "$tree/guest/camera" 'GPL-3.0-or-later' $own
Add-Component $guest 'reims-graphics.bundle' 'v0.12.0' ("https://github.com/steelbrain/reims-vgpu/tree/e343e4c18365b9e0fcd17b6f6b4bdc8f9fa9fbf1" +
  "  |  $tree/gpu/patches/reims-vgpu  |  $tree/gpu/bundle") 'GPL-2.0-or-later OR LGPL-3.0-or-later; parts GPL-3.0-or-later' (@(Get-LicenseFile $Reims) + $own)
$installer = 'Installer'
Add-Component $installer 'Inno Setup' '7.1.1' 'https://github.com/jrsoftware/issrc' 'Inno Setup License' (Get-LicenseFile $Inno)

if ($problems.Count) {
  $problems | Sort-Object -Unique | ForEach-Object { Write-Host "  $_" }
  Write-Host "$(@($problems | Sort-Object -Unique).Count) problems; nothing was written"
  exit 1
}

# One row to a component: its versions together, with the numbers of their texts.
$rows = foreach ($same in $components | Group-Object Group, Name, License) {
  $first = $same.Group[0]
  [pscustomobject]@{
    Group = $first.Group; Name = $first.Name; License = $first.License; Source = $first.Source
    Version = ($same.Group.Version | Where-Object { $_ } | Sort-Object -Unique) -join ', '
    Texts = ($same.Group.Texts | Sort-Object -Unique | ForEach-Object { "[$_]" }) -join ' '
  }
}

$list = New-Object Text.StringBuilder
[void]$list.Append("Third-party software in these programs, and its licenses`n`n" +
  "Made by scripts/collect-licenses.ps1. The numbers are those of the texts below.`n" +
  "Those of the Rust standard library come with the programs, in rust-standard-library.html.`n")
foreach ($name in $here, $tool, $graphics, $runtime, $guest, $installer) {
  $group = @($rows | Where-Object Group -EQ $name | Sort-Object Name)
  [void]$list.Append("`n$name`n")
  foreach ($r in $group) {
    $source = if ($r.Source) { "  |  $($r.Source)" }
    [void]$list.Append("  $("$($r.Name) $($r.Version)".Trim())  |  $($r.License)  |  $($r.Texts)$source`n")
  }
  if ($name -eq $runtime) {
    [void]$list.Append("  Rust standard library  |  MIT OR Apache-2.0, and others  |  rust-standard-library.html  |  https://www.rust-lang.org`n")
  }
}
for ($i = 0; $i -lt $texts.Count; ++$i) { [void]$list.Append("`n$('=' * 80)`n[$($i + 1)]`n`n$($texts[$i])`n") }

$newList = $list.ToString()
$listFile = Join-Path $Root 'third_party\licenses\THIRD_PARTY_LICENSES.txt'
if ($Check) {
  $old = if (Test-Path $listFile) { [IO.File]::ReadAllText($listFile).Replace("`r`n", "`n") }
  if ($old -cne $newList) { Write-Host 'not up to date: run scripts/collect-licenses.ps1'; exit 1 }
  Write-Host 'up to date'
  exit 0
}
New-Item -ItemType Directory -Force (Split-Path $listFile), $Out | Out-Null
[IO.File]::WriteAllText($listFile, $newList)
Copy-Item $listFile, $own $Out -Force
Copy-Item $rustTexts (Join-Path $Out 'rust-standard-library.html') -Force
Write-Host "$(@($rows).Count + 1) components, $($texts.Count) texts"