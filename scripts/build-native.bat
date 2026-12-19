@echo off
setlocal
set "ROOT=%~dp0.."
call "C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars64.bat" >nul
if errorlevel 1 (
  echo Could not initialise the Visual Studio x64 build environment.
  exit /b 1
)
if not exist "%ROOT%\native\out" mkdir "%ROOT%\native\out"
cl /nologo /c /std:c++20 /O1 /MD /EHsc /W3 /GL /Gy /DUNICODE /D_WIN32_WINNT=0x0A00 ^
  /I"%ROOT%\third_party\eos-sdk\include" ^
  /I"%JAVA_HOME%\include" /I"%JAVA_HOME%\include\win32" ^
  "%ROOT%\native\src\eoslan_native.cpp" ^
  /Fo:"%ROOT%\native\out\eoslan_native.obj"
if errorlevel 1 exit /b 1
cl /nologo /c /std:c++20 /O1 /MD /EHsc /W3 /GL /Gy /DUNICODE /D_WIN32_WINNT=0x0A00 ^
  /I"%ROOT%\third_party\eos-sdk\include" ^
  /I"%JAVA_HOME%\include" /I"%JAVA_HOME%\include\win32" ^
  "%ROOT%\native\src\platform_win.cpp" ^
  /Fo:"%ROOT%\native\out\platform_win.obj"
if errorlevel 1 exit /b 1
link /nologo /DLL /LTCG /OPT:REF /OPT:ICF /OUT:"%ROOT%\native\out\eoslan_native.dll" ^
  /IMPLIB:"%ROOT%\native\out\eoslan_native.lib" ^
  "%ROOT%\native\out\eoslan_native.obj" "%ROOT%\native\out\platform_win.obj" ^
  ws2_32.lib bcrypt.lib winmm.lib
if errorlevel 1 exit /b 1
echo Built %ROOT%\native\out\eoslan_native.dll
