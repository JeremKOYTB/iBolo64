# SPDX-License-Identifier: GPL-3.0-or-later
#
# Repeats guest tests side by side, for faults that show only now and then.
# A run that takes longer than -Timeout counts as hung and is left running for a debugger.
#
#   tests/stress.ps1 [-Tests fork_threads,threads] [-Seconds 50] [-Timeout 30]
param(
  [string[]]$Tests = @('fork_threads', 'fork_threads', 'threads', 'shared'),
  [int]$Seconds = 50,
  [int]$Timeout = 30,
  [string]$Build = (Join-Path $PSScriptRoot '..\_build\main')
)
$Build = (Resolve-Path $Build).Path
$jobs = foreach ($test in $Tests) {
  Start-Job -ArgumentList $Build, $test, $Seconds, $Timeout -ScriptBlock {
    param($build, $test, $seconds, $timeout)
    $errors = [IO.Path]::GetTempFileName()
    $end = (Get-Date).AddSeconds($seconds)
    $runs = 0; $bad = @()
    while ((Get-Date) -lt $end -and -not $bad) {
      $p = Start-Process "$build\ikernel.exe" -ArgumentList "`"$build\guest\$test`"" -PassThru -NoNewWindow `
        -RedirectStandardError $errors
      $null = $p.Handle  # keeps the exit code readable
      if (-not $p.WaitForExit($timeout * 1000)) { $bad += "hung, process $($p.Id)" }
      elseif ($p.ExitCode) { $bad += "exit code $($p.ExitCode): $((Get-Content $errors -TotalCount 3) -join ' | ')" }
      $runs++
    }
    if (-not $bad) { Remove-Item $errors }
    [pscustomobject]@{ Test = $test; Runs = $runs; Failure = $bad -join '; ' }
  }
}
$results = $jobs | Wait-Job | Receive-Job
$jobs | Remove-Job
$results | Select-Object Test, Runs, Failure | Format-Table -AutoSize -Wrap | Out-String | Write-Host
if ($results | Where-Object Failure) { exit 1 }
exit 0
