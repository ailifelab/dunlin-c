@echo off
call C:\BuildTools\Common7\Tools\VsDevCmd.bat -arch=arm64 -host_arch=arm64 >nul
cd /d C:\DunlinFilterBuild
cl /nologo "%~dp0review.c" /I"%~dp0c\Include\10.0.26100.0\km" /link fltlib.lib user32.lib
cl /nologo "%~dp0desktop.c" /link /subsystem:windows
