# Starts the Atlas backend on port 8765 (creates a virtualenv on first run).
# First run: Windows Firewall asks about python.exe -> allow on PRIVATE networks only.
$ErrorActionPreference = 'Stop'
Set-Location $PSScriptRoot
if (-not (Test-Path .\.env)) { Write-Host "backend\.env missing - copy .env.example to .env and fill it in"; exit 1 }
if (-not (Test-Path .\.venv)) {
    python -m venv .venv
    .\.venv\Scripts\python.exe -m pip install --upgrade pip
    .\.venv\Scripts\python.exe -m pip install -r requirements.txt
}
$ip = (Get-NetIPAddress -AddressFamily IPv4 | Where-Object { $_.InterfaceAlias -match 'Wi-?Fi|WLAN' -and $_.IPAddress -notmatch '^169' } | Select-Object -First 1).IPAddress
Write-Host "Atlas backend - set BACKEND_HOST to `"$ip`" in include/secrets.h"
.\.venv\Scripts\python.exe -m uvicorn server:app --host 0.0.0.0 --port 8765
