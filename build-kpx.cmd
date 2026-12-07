@echo off
setlocal
cd /d "%~dp0"
call "c:\Repos\kingpin_decomp-stevecarratt\tools\vc14env.cmd" nmake /nologo /f kpx.mak %*
