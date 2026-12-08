# Host tests for pure firmware logic. Compiles with gcc inside WSL (Ubuntu),
# because the ESP-IDF clang has no host backend.
# Usage: powershell -ExecutionPolicy Bypass -File tests\host\run.ps1
$ErrorActionPreference = 'Stop'
$root = (Resolve-Path (Join-Path $PSScriptRoot '..\..')).Path
$drive = $root.Substring(0, 1).ToLower()
$wslRoot = '/mnt/' + $drive + ($root.Substring(2) -replace '\\', '/')

# Each entry: test file, then the firmware sources it links against.
$suites = @(
    @{ Name = 'status_led_logic'; Srcs = @('main/status_led_logic.c'); Test = 'tests/host/status_led_logic_test.c' },
    @{ Name = 'mavlink_udp_logic'; Srcs = @('main/mavlink_udp_logic.c'); Test = 'tests/host/mavlink_udp_logic_test.c' },
    @{ Name = 'mavlink_stats'; Srcs = @('main/mavlink_stats.c'); Test = 'tests/host/mavlink_stats_test.c' }
)

$failed = $false
foreach ($s in $suites) {
    $srcs = ($s.Srcs -join ' ')
    $cmd = "cd '$wslRoot' && gcc -std=c11 -Wall -Wextra -Werror -I main $srcs $($s.Test) -o /tmp/$($s.Name)_test && /tmp/$($s.Name)_test"
    Write-Host "== $($s.Name)"
    wsl.exe -e sh -c $cmd
    if ($LASTEXITCODE -ne 0) { $failed = $true }
}
if ($failed) { Write-Host 'HOST TESTS FAILED'; exit 1 }
Write-Host 'HOST TESTS: all suites passed'
exit 0
