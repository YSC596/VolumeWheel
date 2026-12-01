# VolumeWheel · 滚轮调音量（超轻量单文件 EXE）

简体中文 | [English](README-EN.md)

> ⚠️ **仅支持 Windows 64 位（Windows 7+ x64）；无 32 位构建。**
> ⚠️ **授权：PolyForm Noncommercial 1.0.0 — 仅限个人非商业用途，禁止商用。**

A tiny Win32 C utility that adjusts the system volume with the mouse wheel. Double-click, scroll at the cursor to pop up a compact volume card, and the process exits when you close it — no tray icon, no startup entry, no background residue. Two builds are available: in-app scrolling and desktop-global scrolling. The shipped EXEs are ~47 KB each and link only four system DLLs, with no C runtime dependency.

双击 → 鼠标位置弹出音量卡片 → 调节音量 → 关闭后进程直接结束，后台零残留。

| 文件 | 滚轮生效范围 | 关闭方式 |
|---|---|---|
| `VolumeWheel.exe` | 仅在卡片上滚动 | × / Esc / 右键 |
| `VolumeWheel_Global.exe` | 桌面任意位置滚动 | **卡片外单击左键** / × / Esc / 右键 |

## 图标

两个 EXE 现在都内嵌了图标，资源管理器里不再是通用白板图标：

| 文件 | 图标 | 含义 |
|---|---|---|
| `VolumeWheel.exe` | 深色圆角底 + 白喇叭 + 蓝声波 + 蓝色音量条 | 与卡片 UI 同一套配色 |
| `VolumeWheel_Global.exe` | 同上 + **一圈蓝色外环** + 右上角蓝点 | 外环表示「桌面全局生效」 |

图标是纯几何绘制（无位图素材），用 `make_icons.py` 生成，包含 **16 / 24 / 32 / 48 / 64** 五种尺寸的 32bpp DIB，`icon.rc` 可直接被 `windres` / MSVC `rc` 引用；交付版由 `add_icon.py` 把 `.ico` 注入 PE 的 `.rsrc` 节（RT_ICON + RT_GROUP_ICON），不依赖任何资源编译器。

**关于体积与内存**：256px 的 32bpp 图标单个就占 256KB，会把 11KB 的 EXE 撑到 385KB，所以最大只做到 64px——简洁几何风在「超大图标」视图放大后依然清楚。加上图标后 EXE 是 **47 KB / 47.6 KB**。图标数据在 `.rsrc` 节里**按需分页**：程序自己运行时不会把它读进工作集，资源管理器显示图标时读的是 Explorer 自己的进程；空闲 1.2 秒后的工作集压缩照旧，运行内存几乎不变。

想换图标：改 `make_icons.py` 里的配色/形状 → `python make_icons.py` → 用 `build.bat` 重编（或 `python add_icon.py bare.exe xxx.ico out.exe`）。`python verify_icon.py 两个exe` 可校验资源树是否完整。

## 交互方式

| 操作 | 效果 |
|---|---|
| **滚轮向上 / 向下滚一格** | 音量 **+2% / −2%**，严格按整数百分点累加，不漂移 |
| **鼠标左键单击底部音量条** | 直接跳到点击位置对应的音量 |
| **在音量条上按住左键拖动** | 连续跟随调节；拖出条外会自动钳到 0% 或 100% |
| 拖动卡片其它区域 | 移动卡片位置 |
| 点右上角 × / 按 Esc / 点右键 | 关闭并退出进程 |
| 全局版：卡片外单击左键 | 关闭并退出进程 |

音量条右端的小圆点就是可拖动的把手。条上下各留了 8px 容差，不用精确点在那 6px 高的线上。

**关于「一格 2%」**：`STEP` 定义为 2，高精度滚轮/触控板的细分 delta 会累积到整格才生效。全局版统一由低级钩子转发滚轮、窗口忽略自己那条，避免鼠标在卡片内时一次滚动被处理两次（曾导致每格 4%）。钩子万一装不上会自动退化为「仅卡片内滚轮可用」。

点击/拖动设置音量走的是同一个 `SetMasterVolumeLevelScalar`，和滚轮、任务栏滑块同源；设置后 80ms 从系统读回对齐，所以数字始终跟任务栏一致。

## 之前几版失败的根因：接口 GUID 抄错了

| 接口 | 之前写错的 | SDK 头文件里的正确值 |
|---|---|---|
| `IID_IAudioEndpointVolume` | `5CDF2C82-841E-4546-9722-0CF74078`**`2829`** | `5CDF2C82-841E-4546-9722-0CF74078`**`229A`** |
| `IID_IAudioEndpointVolumeCallback` | `657804FA-D6AD-4496-8A60-352752AF`**`5F2B`** | `657804FA-D6AD-4496-8A60-352752AF`**`4F89`** |

`IMMDevice::Activate` 拿着错的 IID 请求接口，系统不认 → 曾出现过 `ERR … @5`、一直 `?`、以及退化到 winmm mixer 的假 100%。现在源码定义 `INITGUID` 后直接引用官方头文件导出的符号，不再手抄任何 GUID。

读数是 `GetMasterVolumeLevelScalar() × 100` 四舍五入，与微软官方「镜像 SndVol / 任务栏音量滑块」示例的换算一致；音量变化由 `IAudioEndpointVolumeCallback` 事件驱动刷新，不轮询。

### 保留的健壮性设计

- COM 初始化放在消息泵启动之后（`WM_APP_INIT`），窗口首帧显示 `...`，读到值立刻变成真实数字，不闪 50%。
- 默认设备按 `eConsole → eMultimedia → eCommunications` 依次尝试，都失败再枚举全部活动输出端点。
- 启动后 300 / 900 / 2000ms 三次复读，覆盖声卡驱动慢启动。
- 模拟音量键带 `MapVirtualKey` scan code；Core Audio 写入失败时才回退。
- 失败时小字仍显示 `ERR XXXXXXXX @N` 便于定位（@5 = Activate、@6 = 读值），正常情况下不会出现。

### 数字与任务栏差一点

- 差 1~2 点：Windows 滑块自身取整，正常。
- 差很多：多半看的是**音量合成器里某个应用的音量**（本程序控设备主音量），或装了 Realtek / Dolby / 厂商音效面板、ModernFlyouts 等第三方 OSD。

## 轻量性

- 纯 Win32 C + GDI 自绘，无 .NET / Python / Qt / Electron / 第三方框架。
- `-nostdlib` 编译，**不链接 C 运行时**；导入表只有 `KERNEL32 / USER32 / GDI32 / ole32` 四个系统 DLL，Win7+ 无需 VC++ 运行库。
- 无托盘、无自启、无额外线程、无轮询；`GetMessage` 阻塞等消息，空闲 CPU 0%。
- 空闲 1.2 秒 `SetProcessWorkingSetSize(-1,-1)` 把物理工作集交还系统。
- 关窗即：卸载钩子 → 注销回调 → 释放接口 → `ExitProcess`，后台零残留。
- 单实例：重复双击只把已有卡片推到前面并重新读音量。

## 可调参数（源码顶部）

| 宏 | 含义 | 默认 |
|---|---|---|
| `STEP` | 每滚一格调节的百分点 | 2 |
| `BAR_PAD` | 音量条点击/拖动容差（px） | 8 |
| `IDLE_MS` | 空闲多久压缩工作集 | 1200 |
| `RESYNC_MS` | 设置后从系统读回对齐的延时 | 80 |
| `WIN_W` / `WIN_H` | 卡片尺寸 | 272 / 84 |

## 编译

装好 MinGW-w64 / TDM-GCC 后双击 `build.bat`：优先用 `windres` 编译 `icon.rc`，没有 windres 时自动改用 `python add_icon.py` 注入（只需 Python，不需要 PIL）。MSVC 命令在脚本末尾。

**依赖澄清**：只有 `make_icons.py`（从零生成图标文件）需要 Pillow；`add_icon.py`、`verify_icon.py`、`build.bat` 全部只用 Python 标准库 / 系统工具，无需 Pillow。

复现交付的无 CRT 版：

```sh
Z=/path/to/zig/lib
zig cc -target x86_64-windows-gnu -std=c99 -Os \
  -nostdlib -nodefaultlibs -fno-builtin -fno-stack-protector -fno-stack-check \
  -ffunction-sections -fdata-sections \
  -isystem "$Z/include" -isystem "$Z/libc/include/any-windows-any" \
  -D__MSVCRT_VERSION__=0xE00 -D_WIN32_WINNT=0x0a00 -D__CRT__NO_INLINE \
  -Wl,--gc-sections -Wl,--subsystem,windows -Wl,--entry,WinMainCRTStartup -Wl,--strip-all \
  VolumeWheel.c -o bare.exe -lkernel32 -luser32 -lgdi32 -lole32
python add_icon.py bare.exe VolumeWheel.ico VolumeWheel.exe
# 再加 -DGLOBAL_HOOK 与 VolumeWheel_Global.ico 编译第二个
```

`-fno-builtin` 是必需的：否则编译器可能把清零循环优化成 `memset` 调用，无 CRT 时会链接失败。`-DWITH_CRT` 表示交给系统 CRT 启动；不定义时源码自带 `WinMainCRTStartup`。

## 下载 / Downloads

预编译 EXE 与源码打包请到 Releases 页面获取：
https://github.com/YSC596/VolumeWheel/releases

![图标预览](图标预览.png)

## 授权 / License

本项目采用 **PolyForm Noncommercial 1.0.0**：允许个人非商业使用、修改与再分发，**禁止任何商业用途**。
该许可不是 OSI 认证的开源许可证，请勿与 MIT / GPL 等混淆。完整条款见 [LICENSE](LICENSE)。

作者 / Copyright: YSC596
