@echo off
::-----------------------------------------------------------------------------------
:: Build and run the automated tests. Use it before committing a change.
::	RunUnitTest.bat			: Run every tests
::	RunUnitTest.bat 1			: Same, without waiting for a key press at the end
::	RunUnitTest.bat 1 Texture	: Only run tests with a name containing 'Texture'
:: Exit code is 0 when every tests passed (known bugs excluded)
::-----------------------------------------------------------------------------------
setlocal
pushd "%~dp0"
set RESULT=1

:: Find latest Visual Studio installed
set VSWHERE="%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
set VSVERSION=
set MSBUILD=
for /f "tokens=1 delims=." %%v in ('%VSWHERE% -latest -products * -requires Microsoft.Component.MSBuild -property installationVersion') do set VSVERSION=%%v
for /f "delims=" %%p in ('%VSWHERE% -latest -products * -requires Microsoft.Component.MSBuild -find MSBuild\**\Bin\MSBuild.exe') do set "MSBUILD=%%p"
set VSNAME=
if "%VSVERSION%" == "18" set VSNAME=vs2026
if "%VSVERSION%" == "17" set VSNAME=vs2022
if "%VSVERSION%" == "16" set VSNAME=vs2019
if "%VSVERSION%" == "15" set VSNAME=vs2017
if "%VSNAME%" == "" (
	echo No supported Visual Studio found.
	goto end
)

echo Generating projects...
call "%~dp0GenerateProject.bat" 1 > nul
if errorlevel 1 (
	echo Failed generating the projects. Run GenerateProject.bat for details.
	goto end
)

echo Building tests with %VSNAME%...
"%MSBUILD%" "_projects\%VSNAME%_netImgui_UnitTest.sln" /m /nologo /verbosity:minimal /p:Configuration=MSBuild_Debug /p:Platform=x64
if errorlevel 1 (
	echo Failed building the tests.
	goto end
)

echo.
echo ======================================= CLIENT =======================================
"_bin\%VSNAME%_MSBuild_win64\ClientUnitTest_Debug.exe" %2
set RESULT_CLIENT=%ERRORLEVEL%
echo.
echo ======================================= SERVER =======================================
"_bin\%VSNAME%_MSBuild_win64\ServerUnitTest_Debug.exe" %2
set RESULT_SERVER=%ERRORLEVEL%

:: Exit code 2 means that no test matched the name, fine when the other program has some
set RESULT=0
if %RESULT_CLIENT% == 2 if %RESULT_SERVER% == 2 set RESULT=1
if not %RESULT_CLIENT% == 0 if not %RESULT_CLIENT% == 2 set RESULT=1
if not %RESULT_SERVER% == 0 if not %RESULT_SERVER% == 2 set RESULT=1

:end
popd
if not "%1" == "1" pause
exit /b %RESULT%