@echo off
REM Windows entry point. Usage: compile.bat amd64 kernels\kernels.c
setlocal
if "%LLVM_PREFIX%"=="" (
  echo Set LLVM_PREFIX to an LLVM 24.0.0git SDK containing clang.exe and llc.exe
  exit /b 1
)
python "%~dp0compile.py" %*
