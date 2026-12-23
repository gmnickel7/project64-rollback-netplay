@ECHO OFF
REM Applies Source\GLideN64\patches\*.patch to the GLideN64 submodule. Run by
REM GLideN64.vcxproj before it compiles; a patch already in place is left alone.
SETLOCAL
set repo=%~dp0Source
for %%p in ("%~dp0patches\*.patch") do call :Apply "%%~fp" || exit /B 1
exit /B 0

:Apply
git -C "%repo%" apply --reverse --check --ignore-whitespace "%~1" > NUL 2>&1
if not errorlevel 1 exit /B 0
git -C "%repo%" apply --ignore-whitespace "%~1"
if errorlevel 1 (
    echo %~nx1 : error : does not apply to the GLideN64 source
    exit /B 1
)
echo Applied %~nx1
exit /B 0
