@echo off
call "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars32.bat" >nul
cd /d "%~dp0"
cl /nologo /W3 /MT /EHsc /DRL_UPDATE_KEY=\"test_key.h\" /I. update_test.cpp /Fe:rlo_check.exe
