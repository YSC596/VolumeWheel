@echo off
rem ============================================================
rem  VolumeWheel 一键重编译（MinGW-w64 / TDM-GCC，gcc 需在 PATH 中）
rem  交付目录里的 EXE 是 Zig「无 CRT」编译 + Python 注入图标的约 47 KB 版；
rem  本脚本用普通 gcc 重编会带上 C 运行时，体积约几十 KB，功能相同。
rem  图标通过 icon.rc 引入；若没有 windres，会自动改用 add_icon.py 注入。
rem ============================================================
setlocal

set CFLAGS=-std=c99 -Os -s -mwindows -DWITH_CRT -fno-ident -ffunction-sections -fdata-sections -static-libgcc -Wno-unused-parameter
set LIBS=-Wl,--gc-sections -lole32 -luser32 -lgdi32 -lkernel32

where windres >nul 2>nul
if %errorlevel%==0 goto use_windres
goto use_python

:use_windres
echo [图标] 使用 windres 编译 icon.rc
windres icon.rc -O coff -o icon_mini.res
if errorlevel 1 goto fail
windres -DGLOBAL_HOOK icon.rc -O coff -o icon_global.res
if errorlevel 1 goto fail

echo [1/2] 编译 窗口内滚轮版...
gcc %CFLAGS% VolumeWheel.c icon_mini.res -o VolumeWheel.exe %LIBS%
if errorlevel 1 goto fail
echo [2/2] 编译 全局滚轮版...
gcc %CFLAGS% -DGLOBAL_HOOK VolumeWheel.c icon_global.res -o VolumeWheel_Global.exe %LIBS%
if errorlevel 1 goto fail
del icon_mini.res icon_global.res >nul 2>nul
goto done

:use_python
echo [图标] 未找到 windres，改用 Python 脚本 add_icon.py 注入
echo        需要 python3；若 .ico 不存在，先运行 python make_icons.py
if not exist VolumeWheel.ico python make_icons.py
if not exist VolumeWheel.ico goto fail

echo [1/2] 编译 窗口内滚轮版...
gcc %CFLAGS% VolumeWheel.c -o VolumeWheel_bare.exe %LIBS%
if errorlevel 1 goto fail
python add_icon.py VolumeWheel_bare.exe VolumeWheel.ico VolumeWheel.exe
if errorlevel 1 goto fail
del VolumeWheel_bare.exe >nul 2>nul

echo [2/2] 编译 全局滚轮版...
gcc %CFLAGS% -DGLOBAL_HOOK VolumeWheel.c -o VolumeWheel_Global_bare.exe %LIBS%
if errorlevel 1 goto fail
python add_icon.py VolumeWheel_Global_bare.exe VolumeWheel_Global.ico VolumeWheel_Global.exe
if errorlevel 1 goto fail
del VolumeWheel_Global_bare.exe >nul 2>nul
goto done

:done
echo.
echo 完成：VolumeWheel.exe / VolumeWheel_Global.exe
echo 校验图标：python verify_icon.py VolumeWheel.exe VolumeWheel_Global.exe
echo 提示：想复现交付版那种无 CRT 的 EXE，见 README.md 末尾的 Zig 命令。
goto :eof

:fail
echo 编译失败，请确认已安装 MinGW-w64（含 windres）或 python3。
echo.
echo MSVC 用户可用（带 CRT）：
echo   rc /fo icon_mini.res icon.rc
echo   rc /d GLOBAL_HOOK /fo icon_global.res icon.rc
echo   cl /nologo /O1 /GL /Gy /DWITH_CRT VolumeWheel.c icon_mini.res /link /SUBSYSTEM:WINDOWS /OPT:REF /OPT:ICF /LTCG ole32.lib user32.lib gdi32.lib
echo   cl /nologo /O1 /GL /Gy /DWITH_CRT /DGLOBAL_HOOK VolumeWheel.c icon_global.res /link /SUBSYSTEM:WINDOWS /OPT:REF /OPT:ICF /LTCG ole32.lib user32.lib gdi32.lib /OUT:VolumeWheel_Global.exe
pause
