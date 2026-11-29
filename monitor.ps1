# Opens the Atlas serial monitor on COM5. Type commands (help, status, tone, rec, play ...) + Enter.
# Ctrl+C quits. Press EN on the board to reboot.
$env:Path = [Environment]::GetEnvironmentVariable('Path','Machine') + ';' + [Environment]::GetEnvironmentVariable('Path','User')
Set-Location $PSScriptRoot
python -m platformio device monitor --echo --eol LF
