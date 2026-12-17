@echo off
setlocal
set "ROOT=%~dp0.."
call "C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars64.bat" >nul
if errorlevel 1 (
  echo Could not initialise the Visual Studio x64 build environment.
  exit /b 1
)
if not exist "%ROOT%\native\out" mkdir "%ROOT%\native\out"
cl /nologo /std:c++20 /O2 /MT /LD /EHsc /W3 /DUNICODE /D_WIN32_WINNT=0x0A00 ^
  /I"%ROOT%\third_party\eos-sdk\include" ^
  /I"%JAVA_HOME%\include" /I"%JAVA_HOME%\include\win32" ^
  "%ROOT%\native\src\eoslan_native.cpp" ^
  /Fe:"%ROOT%\native\out\eoslan_native.dll" ^
  /Fo:"%ROOT%\native\out\eoslan_native.obj" ^
  /link /IMPLIB:"%ROOT%\native\out\eoslan_native.lib"
if errorlevel 1 exit /b 1
echo Built %ROOT%\native\out\eoslan_native.dll
