# SPDX-License-Identifier: GPL-3.0-or-later
#
# The installer, for real but into a folder of its own: installs, updates, leaves a running iOS alone and
# removes everything it brought. Not for a computer where iBolo64 is installed: Windows knows only one.
#
#   tests/installer.ps1 [-Setup FILE] [-App FOLDER] [-Build FOLDER]
param([string]$Root = (Split-Path -Parent $PSScriptRoot), [string]$Setup = (Join-Path $Root '_build\package\iBolo64-setup.exe'),
  [string]$App = (Join-Path $Root '_build\package\iBolo64'), [string]$Build = (Join-Path $Root '_build\main'))
$ErrorActionPreference = 'Stop'
$key = 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Uninstall\{6E0B5A52-7C39-4E0F-9D5B-3B1F64A1B064}_is1'
if (Test-Path $key) { throw 'iBolo64 is installed here: remove it first' }
$base = Join-Path $env:TEMP "ibolo64-installer-$PID"
$to = Join-Path $base 'i Bolo'
$quiet = '/VERYSILENT', '/SUPPRESSMSGBOXES', '/NORESTART'
$script:bad = 0
function Test-That([string]$Name, [bool]$Holds) { if ($Holds) { "ok $Name" } else { ++$script:bad; "FAILED $Name" } }
function Invoke-Setup {
  (Start-Process $Setup ($quiet + '/LANG=zh' + '/MERGETASKS=!desktopicon' + "`"/DIR=$to`"" + "`"/LOG=$base\setup.log`"") -Wait -PassThru).ExitCode
}
function Invoke-Removal { (Start-Process "$to\unins000.exe" $quiet -Wait -PassThru).ExitCode }
function Get-Content-Of([string]$Folder) {
  $length = (Get-Item -LiteralPath $Folder).FullName.Length
  (Get-ChildItem -LiteralPath (Get-Item -LiteralPath $Folder).FullName -Recurse -File | Where-Object Name -NotMatch '^unins\d+\.' |
    ForEach-Object { "$($_.FullName.Substring($length)) $((Get-FileHash -LiteralPath $_.FullName).Hash)" } | Sort-Object) -join "`n"
}
New-Item -ItemType Directory $base | Out-Null
$session = $null
try {
  $expected = Get-Content-Of $App
  Test-That 'installs' ((Invoke-Setup) -eq 0)
  Test-That 'all files are there' ((Get-Content-Of $to) -ceq $expected)
  Test-That 'Windows knows it' (Test-Path $key)
  & "$to\bin\ibolo64.exe" help | Out-Null
  Test-That 'it runs' ($LASTEXITCODE -eq 0)

  [IO.File]::WriteAllText("$to\bin\of an old version.dll", 'x')
  Test-That 'installs over itself' ((Invoke-Setup) -eq 0)
  Test-That 'nothing old is left' ((Get-Content-Of $to) -ceq $expected)

  # A session with a guest program that waits.
  New-Item -ItemType Directory "$base\system\root\dev" | Out-Null
  $session = Start-Process "$to\bin\ikernel.exe" "--no-window --root `"$base\system\root`" `"$Build\guest\waits`"" -WindowStyle Hidden -PassThru
  Start-Sleep -Milliseconds 500
  Test-That 'not over a running iOS' ((Invoke-Setup) -ne 0)
  [void](Invoke-Removal)
  Test-That 'a running iOS is not removed' (-not $session.HasExited -and (Get-Content-Of $to) -ceq $expected)
} finally {
  if ($session -and -not $session.HasExited) { Stop-Process -Id $session.Id -Force; $session.WaitForExit() }
  if (Test-Path "$to\unins000.exe") { [void](Invoke-Removal) }
}
Test-That 'removes itself' (-not (Test-Path $to) -and -not (Test-Path $key))
if ($script:bad) { "see $base"; exit 1 }
Remove-Item -Recurse -Force $base
