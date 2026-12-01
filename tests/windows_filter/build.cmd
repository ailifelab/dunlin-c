@echo off
call C:\BuildTools\Common7\Tools\VsDevCmd.bat -arch=arm64 -host_arch=arm64 >nul
set "KIT=%~dp0c"
if not exist C:\DunlinFilterBuild mkdir C:\DunlinFilterBuild
cd /d C:\DunlinFilterBuild
cl /nologo /c /kernel /GS- /D_ARM64_ /DARM64 /D_KERNEL_MODE /I"%KIT%\Include\10.0.26100.0\km" "%~dp0filter.c" || exit /b 1
link /nologo /driver /subsystem:native /entry:DriverEntry /out:DunlinFixture.sys filter.obj /libpath:"%KIT%\Lib\10.0.26100.0\km\ARM64" ntoskrnl.lib fltMgr.lib || exit /b 1
