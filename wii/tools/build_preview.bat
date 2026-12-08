@echo off
call "D:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars64.bat" >nul
cl /nologo /O2 /W3 /I..\source /Fe:%1\preview.exe /Fo:%1\ preview.c ..\source\ui.c ..\source\font8x16.c
