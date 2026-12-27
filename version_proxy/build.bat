@echo off
call "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars32.bat" >nul
cd /d "%~dp0"
set IMGUI=..\third_party\imgui
rem the Terms for the first-start setup window (resource TERMS): next to this folder here, in lumline\ in the repo
if exist ..\TERMS.txt (copy /y ..\TERMS.txt terms.txt >nul) else (copy /y ..\lumline\TERMS.txt terms.txt >nul)
rc /nologo version.rc || exit /b 1
rem "build.bat publish" = the publishing build (real Ubisoft accounts only, see playerkey.c) in ..\publish
if /i "%~1"=="publish" goto publish
cl /nologo /O1 /W3 /LD /MT /EHsc /I%IMGUI% /DIMGUI_DISABLE_OBSOLETE_FUNCTIONS /DIMGUI_IMPL_WIN32_DISABLE_GAMEPAD version_proxy.c overlay.cpp %IMGUI%\imgui.cpp %IMGUI%\imgui_draw.cpp %IMGUI%\imgui_tables.cpp %IMGUI%\imgui_widgets.cpp %IMGUI%\backends\imgui_impl_dx9.cpp %IMGUI%\backends\imgui_impl_win32.cpp version.res /link /MAP:version.map /DEF:version.def /OUT:version.dll /NOLOGO
exit /b %errorlevel%
:publish
rem source paths are cut down to the part below online_emu (no local folders in the published DLL)
for %%I in ("%~dp0..") do set "ROOT=%%~fI"
if not exist obj_publish mkdir obj_publish
if not exist ..\publish mkdir ..\publish
cl /nologo /DRL_PUBLISH /d1trimfile:"%ROOT%\\" /Foobj_publish\ /O1 /W3 /LD /MT /EHsc /I%IMGUI% /DIMGUI_DISABLE_OBSOLETE_FUNCTIONS /DIMGUI_IMPL_WIN32_DISABLE_GAMEPAD version_proxy.c overlay.cpp %IMGUI%\imgui.cpp %IMGUI%\imgui_draw.cpp %IMGUI%\imgui_tables.cpp %IMGUI%\imgui_widgets.cpp %IMGUI%\backends\imgui_impl_dx9.cpp %IMGUI%\backends\imgui_impl_win32.cpp version.res /link /MAP:obj_publish\version.map /DEF:version.def /IMPLIB:obj_publish\version_proxy.lib /OUT:..\publish\version.dll /NOLOGO
