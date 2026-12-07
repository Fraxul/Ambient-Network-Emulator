@echo off
rem Builds the portable FLEX/Ambient code for the host with MSVC, runs the self-test, then
rem compares the generated frames against docs/tools/flex_gen.py.
setlocal

set "ROOT=%~dp0.."
set "OUT=%ROOT%\.pio\host"

set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
for /f "usebackq delims=" %%i in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSINSTALL=%%i"
if not defined VSINSTALL (
  echo Visual Studio C++ tools not found
  exit /b 1
)
call "%VSINSTALL%\VC\Auxiliary\Build\vcvars64.bat" >nul 2>&1 || exit /b 1

if not exist "%OUT%" mkdir "%OUT%"

set SOURCES=^
  "%ROOT%\host\HostTest.cpp" ^
  "%ROOT%\src\SelfTest.cpp" ^
  "%ROOT%\src\common\JSONStreamParser.cpp" ^
  "%ROOT%\src\common\USTimeZone.cpp" ^
  "%ROOT%\src\common\UTCDateTime.cpp" ^
  "%ROOT%\src\flex\FlexCodeword.cpp" ^
  "%ROOT%\src\flex\FlexFrameBuilder.cpp" ^
  "%ROOT%\src\flex\FlexFrameTime.cpp" ^
  "%ROOT%\src\flex\FlexSampleEncoder.cpp" ^
  "%ROOT%\src\ambient\AmbientRecords.cpp" ^
  "%ROOT%\src\ambient\BroadcastScheduler.cpp" ^
  "%ROOT%\src\ambient\SyntheticWeather.cpp" ^
  "%ROOT%\src\ambient\TimeSyncSource.cpp" ^
  "%ROOT%\src\ambient\WeatherBroadcastSource.cpp" ^
  "%ROOT%\src\ambient\WeatherTable.cpp" ^
  "%ROOT%\src\net\CaptiveDNSResponder.cpp" ^
  "%ROOT%\src\weather\NWSConversion.cpp" ^
  "%ROOT%\src\weather\NWSResponseParsers.cpp"

cl /nologo /std:c++17 /EHsc /W4 /WX /permissive- /Zc:preprocessor /utf-8 /I "%ROOT%\src" /Fo"%OUT%\\" /Fe"%OUT%\HostTest.exe" %SOURCES% || exit /b 1

echo.
echo === Self-test ===
"%OUT%\HostTest.exe" || exit /b 1

echo.
echo === NWS response fixtures ===
"%OUT%\HostTest.exe" nws "%ROOT%\host\fixtures\nws" || exit /b 1

echo.
echo === Differential test against flex_gen.py ===
python -I "%ROOT%\host\compare_with_reference.py" "%OUT%\HostTest.exe" || exit /b 1
