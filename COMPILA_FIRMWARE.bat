@echo off
rem Compila il firmware granulare e crea l installer offline (pagina HTML).
setlocal
cd /d "%~dp0"
echo.
echo === FM-1 granulare: compilazione ===
echo.
set "FM1_PI32_TOOLCHAIN=C:\JL\pi32"
if not exist "%FM1_PI32_TOOLCHAIN%\bin\clang.exe" (
  echo Non trovo il toolchain JieLi in %FM1_PI32_TOOLCHAIN%.
  echo Installa JieLi 2.5.3 ^(link nel README.md^) e riprova.
  pause
  exit /b 1
)
set "HERE=%~dp0"
if not "%HERE:~40%"=="" (
  echo ATTENZIONE: il percorso di questa cartella e lungo:
  echo   %HERE%
  echo Se la build fallisce con errori di file non trovati, sposta la cartella in C:\fm1 e riprova.
  echo.
)
rem Solo per prove personali: la pagina generata non va distribuita.
set "FM1_SOURCE_URL=https://example.com/fm1-granulare-test-locale"
echo La prima volta scarica il compilatore web WASI SDK ^(518 MB^): puo richiedere vari minuti.
echo Il registro completo finisce in build_log.txt
echo.
powershell -NoProfile -ExecutionPolicy Bypass -Command "try { & '%~dp0sdk\Build.ps1' -Package -Toolchain '%FM1_PI32_TOOLCHAIN%' *>&1 | Tee-Object -FilePath '%~dp0build_log.txt'; exit 0 } catch { ($_ | Out-String) | Tee-Object -FilePath '%~dp0build_log.txt' -Append; exit 1 }"
if errorlevel 1 (
  echo.
  echo *** COMPILAZIONE FALLITA: manda a Claude il file build_log.txt ***
  pause
  exit /b 1
)
echo.
echo *** FATTO ***
echo Installer: build\official-web\FM1-Official-Open-Source.html
echo Manda a Claude il file build_log.txt PRIMA di installare.
explorer "%~dp0build\official-web"
pause
