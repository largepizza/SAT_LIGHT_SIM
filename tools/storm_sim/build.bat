@echo off
rem Builds storm_sim.exe beside the sources (MSVC, AVX2, OpenMP; no dependencies).
setlocal
where cl >nul 2>nul && goto build
for %%E in (Community Professional Enterprise BuildTools) do (
  if exist "%ProgramFiles%\Microsoft Visual Studio\2022\%%E\VC\Auxiliary\Build\vcvars64.bat" (
    call "%ProgramFiles%\Microsoft Visual Studio\2022\%%E\VC\Auxiliary\Build\vcvars64.bat" >nul & goto build)
)
echo no Visual Studio 2022 found & exit /b 1
:build
cd /d "%~dp0"
if not exist out mkdir out
set NAME=%1
if "%NAME%"=="" set NAME=storm_sim
cl /nologo /std:c++20 /O2 /arch:AVX2 /fp:fast /openmp:llvm /EHsc /W3 /D_CRT_SECURE_NO_WARNINGS storm_sim.cpp /Fo:out\%NAME%.obj /Fe:out\%NAME%.exe
