@echo off
cd /d "%~dp0"

title Qwen3-8B Local AI

echo ==================================
echo       Starting Qwen3-8B
echo ==================================

llamafile.exe -m "Qwen3-8B-Q4_K_M.gguf" -p "Hello! Introduce yourself." -i -vv

echo.
echo Qwen3 has exited.
pause
