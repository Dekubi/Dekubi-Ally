@echo off
rem Build, check, deploy and boot-test Dekubi Ally in one go (tools\dekubi_auto.py).
rem Pass --commit "message" to also commit the source when every check passes.
cd /d "%~dp0"
py -3 tools\dekubi_auto.py %*
pause
