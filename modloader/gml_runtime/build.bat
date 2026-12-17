@echo off
rem Builds build\GmlRuntimeProbe.dll and build\LiveReplaceProbe.dll (see README.md and ..\build_yytk_plugin.bat).
call "%~dp0..\build_yytk_plugin.bat" "%~dp0." GmlRuntimeProbe tests\GmlRuntimeProbe.cpp source\GmlRuntime.cpp source\ClrHost.cpp
call "%~dp0..\build_yytk_plugin.bat" "%~dp0." LiveReplaceProbe tests\LiveReplaceProbe.cpp source\GmlRuntime.cpp source\ClrHost.cpp
