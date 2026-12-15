@echo off
rem Builds build\YYCHookDemo.dll (YYC) and build\ScriptHookDemo.dll, build\PostHookDemo.dll,
rem build\ReplaceDemo.dll, build\CombinedHooksDemo.dll (both runners); see ..\build_yytk_plugin.bat.
call "%~dp0..\build_yytk_plugin.bat" "%~dp0." YYCHookDemo example\HookDemo.cpp
if errorlevel 1 exit /b 1
call "%~dp0..\build_yytk_plugin.bat" "%~dp0." ScriptHookDemo example\ScriptHookDemo.cpp
if errorlevel 1 exit /b 1
call "%~dp0..\build_yytk_plugin.bat" "%~dp0." PostHookDemo example\PostHookDemo.cpp
if errorlevel 1 exit /b 1
call "%~dp0..\build_yytk_plugin.bat" "%~dp0." ReplaceDemo example\ReplaceDemo.cpp
if errorlevel 1 exit /b 1
call "%~dp0..\build_yytk_plugin.bat" "%~dp0." CombinedHooksDemo example\CombinedHooksDemo.cpp
