@echo off
rem Compila e roda os testes da logica do Wii no PC (MSVC).
rem Uso: build_tests.bat [pasta_de_saida]
setlocal
set OUT=%~1
if "%OUT%"=="" set OUT=%TEMP%
cd /d "%~dp0"
call "D:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars64.bat" >nul
cl /nologo /W3 /I..\source /Fe:"%OUT%\test_logic.exe" /Fo:"%OUT%\\" test_logic.c ..\source\logic.c >nul || exit /b 1
"%OUT%\test_logic.exe"
