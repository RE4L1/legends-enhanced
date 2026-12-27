@echo off
call "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars32.bat" >nul
cd /d "%~dp0"
cl /nologo /W3 /MT playerkey_test.c /Fe:playerkey_test.exe
cl /nologo /W3 /MT sign_test.c /Fe:sign_test.exe
