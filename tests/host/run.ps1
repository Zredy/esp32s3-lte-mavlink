# Host tests for pure firmware logic. Compiles with gcc inside WSL (Ubuntu),
# because the ESP-IDF clang has no host backend.
# Usage: powershell -ExecutionPolicy Bypass -File tests\host\run.ps1
$ErrorActionPreference = 'Stop'
$root = (Resolve-Path (Join-Path $PSScriptRoot '..\..')).Path
$drive = $root.Substring(0, 1).ToLower()
$wslRoot = '/mnt/' + $drive + ($root.Substring(2) -replace '\\', '/')
$cmd = "cd '$wslRoot' && gcc -std=c11 -Wall -Wextra -Werror -I main main/status_led_logic.c tests/host/status_led_logic_test.c -o /tmp/status_led_logic_test && /tmp/status_led_logic_test"
wsl.exe -e sh -c $cmd
exit $LASTEXITCODE
