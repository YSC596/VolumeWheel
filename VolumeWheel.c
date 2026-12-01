/*
 * VolumeWheel.c —— 超轻量「鼠标滚轮调节系统音量」
 *
 * 编译宏：
 *   (默认)         滚轮只在卡片上生效
 *   -DGLOBAL_HOOK  桌面任意位置滚轮都生效 + 卡片外单击左键退出
 *
 * 【真正的根因，已修复】
 *   前几版手工硬编码的 IID_IAudioEndpointVolume 写错了：
 *     错的：5CDF2C82-841E-4546-9722-0CF740782829
 *     对的：5CDF2C82-841E-4546-9722-0CF74078229A   （来自 SDK 头文件）
 *   IID_IAudioEndpointVolumeCallback 同样抄错：
 *     错的：657804FA-D6AD-4496-8A60-352752AF5F2B
 *     对的：657804FA-D6AD-4496-8A60-352752AF4F89
 *   所以 IMMDevice::Activate 一直失败（卡片显示 ERR ... @5），
 *   进而退化到 mixer 假 100%、或一直显示 ?。
 *
 *   这一版不再手抄任何 GUID：定义 INITGUID 后直接引用头文件里
 *   官方的 CLSID_MMDeviceEnumerator / IID_IMMDeviceEnumerator /
 *   IID_IAudioEndpointVolume / IID_IAudioEndpointVolumeCallback。
 *
 * 依赖：Win7+ / ole32，仅链接系统自带 DLL。无 C 运行时。
 */

#define UNICODE
#define _UNICODE
#define WIN32_LEAN_AND_MEAN
#undef  _WIN32_WINNT
#define _WIN32_WINNT 0x0601
#define COBJMACROS
#define INITGUID          /* 关键：让 DEFINE_GUID 生成官方 GUID 定义，杜绝手抄 */

#include <windows.h>
#include <mmdeviceapi.h>
#include <endpointvolume.h>

#ifndef GET_X_LPARAM
#define GET_X_LPARAM(lp) ((int)(short)LOWORD(lp))
#define GET_Y_LPARAM(lp) ((int)(short)HIWORD(lp))
#endif

int WINAPI WinMain(HINSTANCE, HINSTANCE, LPSTR, int);
#ifndef WITH_CRT
void WINAPI WinMainCRTStartup(void)
{
    ExitProcess((UINT)WinMain(GetModuleHandleW(NULL), NULL,
                              GetCommandLineA(), SW_SHOWDEFAULT));
}
#endif

static BOOL GuidEq(REFIID a, REFIID b)
{
    const unsigned char *x = (const unsigned char *)a;
    const unsigned char *y = (const unsigned char *)b;
    int i;
    for (i = 0; i < 16; i++) if (x[i] != y[i]) return FALSE;
    return TRUE;
}

/* ---------------- 参数 ---------------- */
#define WIN_W        272
#define WIN_H        84
#define STEP         2            /* 每滚一格 = 2 个百分点 */
#define IDLE_MS      1200
#define RESYNC_MS    80
#define CLICK_GRACE  400
/* 音量条几何：Draw / 命中测试 / 点击换算共用同一套常量 */
#define BAR_X        14
#define BAR_Y        (WIN_H - 18)
#define BAR_W        (WIN_W - 28)
#define BAR_H        6
#define BAR_PAD      8            /* 条上下左右的点击/拖动容差 */
#ifdef GLOBAL_HOOK
#define WND_CLASS    L"VolumeWheel_Global"
#else
#define WND_CLASS    L"VolumeWheel_Mini"
#endif

#define WM_APP_WHEEL    (WM_APP + 1)
#define WM_APP_REFRESH  (WM_APP + 2)
#define WM_APP_VOLCHG   (WM_APP + 3)
#define WM_APP_OUTCLICK (WM_APP + 4)
#define WM_APP_INIT     (WM_APP + 5)

/* 失败步骤（仅用于万一失败时显示，正常不会出现） */
#define ST_COINIT    1
#define ST_CREATE    2
#define ST_DEFAULT   3
#define ST_ENUM      4
#define ST_ACTIVATE  5
#define ST_READ      6

/* ---------------- 音量变化回调（4 方法，静态对象） ---------------- */
static HWND g_hwnd;

static HRESULT STDMETHODCALLTYPE VolCb_QueryInterface(
    IAudioEndpointVolumeCallback *p, REFIID riid, void **ppv)
{
    (void)p;
    if (!ppv) return E_POINTER;
    if (GuidEq(riid, &IID_IUnknown) ||
        GuidEq(riid, &IID_IAudioEndpointVolumeCallback)) {
        *ppv = (void *)p; return S_OK;
    }
    *ppv = NULL; return E_NOINTERFACE;
}
static ULONG STDMETHODCALLTYPE VolCb_AddRef(IAudioEndpointVolumeCallback *p)
{ (void)p; return 2; }
static ULONG STDMETHODCALLTYPE VolCb_Release(IAudioEndpointVolumeCallback *p)
{ (void)p; return 1; }
static HRESULT STDMETHODCALLTYPE VolCb_OnNotify(
    IAudioEndpointVolumeCallback *p, AUDIO_VOLUME_NOTIFICATION_DATA *d)
{
    (void)p; (void)d;
    if (g_hwnd) PostMessageW(g_hwnd, WM_APP_VOLCHG, 0, 0);
    return S_OK;
}

static IAudioEndpointVolumeCallbackVtbl g_volcb_vtbl = {
    VolCb_QueryInterface, VolCb_AddRef, VolCb_Release, VolCb_OnNotify
};
static IAudioEndpointVolumeCallback g_volcb;

/* ---------------- 状态 ---------------- */
static HFONT g_font_big, g_font_small;
static IMMDeviceEnumerator  *g_enum;
static IAudioEndpointVolume *g_vol;
static float g_level = 0.5f;
static int   g_pct = 50;
static BOOL  g_have;
static BOOL  g_cb_registered;
static BOOL  g_com_owned;
static BOOL  g_inited;
static BOOL  g_closing;
static UINT  g_err_step;
static HRESULT g_err_hr;
static UINT  g_rebind_tick;
static int   g_acc;
static DWORD g_ignore_until;
static BOOL  g_dragging;          /* 是否正在按住拖动音量条 */
static int   g_last_bar_pct;      /* 拖动时上次设置的百分比，避免重复写 COM */
#ifdef GLOBAL_HOOK
static HHOOK g_hook;
static BOOL  g_hook_failed;       /* 钩子装不上时，退回「窗口自己收滚轮」 */
#endif

static void SetErr(UINT step, HRESULT hr)
{
    if (g_have) return;
    g_err_step = step;
    g_err_hr   = hr;
}

static int PctOf(float f)
{
    int p = (int)(f * 100.0f + 0.5f);   /* 微软 SndVol 镜像示例的换算 */
    if (p < 0) p = 0;
    if (p > 100) p = 100;
    return p;
}

/* ---------------- Core Audio ---------------- */
static BOOL TryDevice(IMMDevice *pDev)
{
    IAudioEndpointVolume *v = NULL;
    HRESULT hr;
    float f;

    if (!pDev) return FALSE;
    /* CLSCTX_ALL，与微软官方示例一致；IID 直接用头文件里的官方符号 */
    hr = IMMDevice_Activate(pDev, &IID_IAudioEndpointVolume,
                            CLSCTX_ALL, NULL, (void **)&v);
    if (FAILED(hr) || !v) { SetErr(ST_ACTIVATE, hr); return FALSE; }

    hr = IAudioEndpointVolume_GetMasterVolumeLevelScalar(v, &f);
    if (FAILED(hr)) {
        g_vol = v;                       /* 接口留着，滚轮仍可写入 */
        SetErr(ST_READ, hr);
        return TRUE;
    }
    g_vol = v;
    g_level = f; g_pct = PctOf(f); g_have = TRUE;
    g_cb_registered = SUCCEEDED(
        IAudioEndpointVolume_RegisterControlChangeNotify(g_vol, &g_volcb));
    return TRUE;
}

static void ReleaseEndpoint(void)
{
    if (g_vol) {
        if (g_cb_registered)
            IAudioEndpointVolume_UnregisterControlChangeNotify(g_vol, &g_volcb);
        IAudioEndpointVolume_Release(g_vol);
        g_vol = NULL;
    }
    g_cb_registered = FALSE;
}

static void VolRebind(void)
{
    static const ERole roles[] = { eConsole, eMultimedia, eCommunications };
    IMMDevice *pDev = NULL;
    IMMDeviceCollection *coll = NULL;
    HRESULT hr;
    UINT n = 0, i;
    int k;
    BOOL ok = FALSE;

    ReleaseEndpoint();
    if (!g_enum) return;

    for (k = 0; k < 3 && !ok; k++) {
        pDev = NULL;
        hr = IMMDeviceEnumerator_GetDefaultAudioEndpoint(g_enum, eRender, roles[k], &pDev);
        if (SUCCEEDED(hr)) {
            ok = TryDevice(pDev);
            IMMDevice_Release(pDev);
        } else SetErr(ST_DEFAULT, hr);
    }
    if (!ok) {
        hr = IMMDeviceEnumerator_EnumAudioEndpoints(g_enum, eRender,
                                                   DEVICE_STATE_ACTIVE, &coll);
        if (SUCCEEDED(hr) && SUCCEEDED(IMMDeviceCollection_GetCount(coll, &n))) {
            for (i = 0; i < n && !ok; i++) {
                pDev = NULL;
                if (SUCCEEDED(IMMDeviceCollection_Item(coll, i, &pDev))) {
                    ok = TryDevice(pDev);
                    IMMDevice_Release(pDev);
                }
            }
        } else SetErr(ST_ENUM, hr);
        if (coll) IMMDeviceCollection_Release(coll);
    }
}

static void VolInit(void)
{
    HRESULT hr;
    if (g_inited) return;
    g_inited = TRUE;
    g_volcb.lpVtbl = &g_volcb_vtbl;
    g_err_step = 0; g_err_hr = 0;

    /* 在消息泵里初始化（WM_APP_INIT 投递后执行），STA 才有泵可用 */
    hr = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    if (SUCCEEDED(hr)) g_com_owned = TRUE;
    else if (hr != RPC_E_CHANGED_MODE) { SetErr(ST_COINIT, hr); return; }

    hr = CoCreateInstance(&CLSID_MMDeviceEnumerator, NULL, CLSCTX_ALL,
                          &IID_IMMDeviceEnumerator, (void **)&g_enum);
    if (FAILED(hr) || !g_enum) {
        SetErr(ST_CREATE, hr); g_enum = NULL; return;
    }
    VolRebind();
}

static void VolRead(void)
{
    float f;
    HRESULT hr;
    if (!g_vol) return;
    hr = IAudioEndpointVolume_GetMasterVolumeLevelScalar(g_vol, &f);
    if (SUCCEEDED(hr)) {
        g_level = f; g_pct = PctOf(f); g_have = TRUE;
    } else if ((GetTickCount() - g_rebind_tick) > 500) {
        g_rebind_tick = GetTickCount();
        SetErr(ST_READ, hr);
        VolRebind();
    }
}

static void VolCleanup(void)
{
    ReleaseEndpoint();
    if (g_enum) { IMMDeviceEnumerator_Release(g_enum); g_enum = NULL; }
    if (g_com_owned) { CoUninitialize(); g_com_owned = FALSE; }
}

static void VolKey(int dir)
{
    BYTE vk = (BYTE)(dir > 0 ? VK_VOLUME_UP : VK_VOLUME_DOWN);
    BYTE sc = (BYTE)MapVirtualKeyW(vk, MAPVK_VK_TO_VSC);
    keybd_event(vk, sc, 0, 0);
    keybd_event(vk, sc, KEYEVENTF_KEYUP, 0);
}

/* 条上/容差区内 -> 可点击、可拖动（该区域必须返回 HTCLIENT 才能收到 WM_LBUTTONDOWN） */
static BOOL InBar(int x, int y)
{
    return (x >= BAR_X - BAR_PAD && x <= BAR_X + BAR_W + BAR_PAD &&
            y >= BAR_Y - BAR_PAD && y <= BAR_Y + BAR_H + BAR_PAD);
}

/* 客户区 x 坐标 -> 0~100，整数运算，拖到条外自动钳到 0 或 100 */
static int BarPctFromX(int x)
{
    int p = ((x - BAR_X) * 100 + BAR_W / 2) / BAR_W;
    if (p < 0) p = 0;
    if (p > 100) p = 100;
    return p;
}

/* 把音量设到指定百分比：单击音量条、按住拖动、都走这里 */
static void SetVolumePct(int pct)
{
    float target;
    int delta, i, n;
    if (pct < 0) pct = 0;
    if (pct > 100) pct = 100;

    VolRead();                        /* 先同步，避免覆盖外部刚改过的音量 */
    target = (float)pct / 100.0f;

    if (g_vol) {
        if (FAILED(IAudioEndpointVolume_SetMasterVolumeLevelScalar(g_vol, target, NULL))) {
            /* 写入失败就退回模拟音量键 */
            delta = pct - g_pct;
            n = (delta > 0 ? delta : -delta) / STEP;
            for (i = 0; i < n; i++) VolKey(delta > 0 ? 1 : -1);
        }
    } else {
        delta = pct - g_pct;
        n = (delta > 0 ? delta : -delta) / STEP;
        for (i = 0; i < n; i++) VolKey(delta > 0 ? 1 : -1);
    }

    g_level = target;
    if (g_have) g_pct = pct;         /* 乐观更新，80ms 后从系统读回对齐 */
    InvalidateRect(g_hwnd, NULL, FALSE);
    SetTimer(g_hwnd, 6, RESYNC_MS, NULL);
    SetTimer(g_hwnd, 1, IDLE_MS, NULL);
}

static void WheelDelta(int delta)
{
    int steps, i, n, newpct;
    g_acc += delta;
    steps = g_acc / WHEEL_DELTA;      /* 高精度滚轮的细分 delta 累积成整格 */
    g_acc -= steps * WHEEL_DELTA;
    if (!steps) return;

    VolRead();
    /* 以「整数百分点」为基准累加，一格恰好 ±STEP，不产生浮点漂移 */
    newpct = g_pct + steps * STEP;
    if (newpct < 0) newpct = 0;
    if (newpct > 100) newpct = 100;
    g_level = (float)newpct / 100.0f;

    {
        BOOL wrote = FALSE;
        if (g_vol && SUCCEEDED(
                IAudioEndpointVolume_SetMasterVolumeLevelScalar(g_vol, g_level, NULL)))
            wrote = TRUE;
        if (!wrote) {
            n = steps > 0 ? steps : -steps;
            for (i = 0; i < n; i++) VolKey(steps > 0 ? 1 : -1);
        }
    }

    if (g_have) g_pct = newpct;
    InvalidateRect(g_hwnd, NULL, FALSE);
    SetTimer(g_hwnd, 6, RESYNC_MS, NULL);
    SetTimer(g_hwnd, 1, IDLE_MS, NULL);
}

/* ---------------- 自绘 ---------------- */
static void Draw(HDC dc, const RECT *rc)
{
    HBRUSH bg   = CreateSolidBrush(RGB(32, 34, 40));
    HBRUSH line = CreateSolidBrush(RGB(72, 76, 88));
    HBRUSH fill = CreateSolidBrush(RGB(96, 182, 255));
    HPEN   pen  = CreatePen(PS_SOLID, 1, RGB(78, 82, 96));
    HGDIOBJ ob, op;
    WCHAR   txt[16], hint[64];
    LPCWSTR exitTxt;
    int     pct = g_pct;
    int     fw, cx;

    ob = SelectObject(dc, bg); op = SelectObject(dc, pen);
    RoundRect(dc, 0, 0, rc->right - 1, rc->bottom - 1, 14, 14);
    SelectObject(dc, op); SelectObject(dc, ob);

    {
        POINT  tri[3] = { {34,30},{46,22},{46,46} };
        HBRUSH fg = CreateSolidBrush(RGB(224, 230, 240));
        ob = SelectObject(dc, fg);
        Rectangle(dc, 22, 33, 34, 45);
        Polygon(dc, tri, 3);
        SelectObject(dc, ob);
        DeleteObject(fg);
        {
            HPEN wave = CreatePen(PS_SOLID, 2, RGB(224, 230, 240));
            op = SelectObject(dc, wave);
            MoveToEx(dc, 51, 30, NULL); LineTo(dc, 56, 26);
            MoveToEx(dc, 51, 40, NULL); LineTo(dc, 58, 46);
            SelectObject(dc, op); DeleteObject(wave);
        }
    }

    if (g_have)       wsprintfW(txt, L"%d%%", pct);
    else if (!g_inited) wsprintfW(txt, L"...");
    else              wsprintfW(txt, L"?");
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, RGB(242, 245, 250));
    ob = SelectObject(dc, g_font_big);
    TextOutW(dc, 72, 12, txt, lstrlenW(txt));
    SelectObject(dc, ob);

#ifdef GLOBAL_HOOK
    exitTxt = L"点框外退出";
#else
    exitTxt = L"× 退出";
#endif
    if (!g_inited)
        wsprintfW(hint, L"正在读取 · %s", exitTxt);
    else if (!g_have)
        wsprintfW(hint, L"ERR %08X @%d · %s", (unsigned)g_err_hr, g_err_step, exitTxt);
    else
        wsprintfW(hint, L"滚轮2%% · 拖条 · %s", exitTxt);
    SetTextColor(dc, RGB(148, 154, 168));
    ob = SelectObject(dc, g_font_small);
    TextOutW(dc, 72, 46, hint, lstrlenW(hint));
    SelectObject(dc, ob);

    ob = SelectObject(dc, line);
    RoundRect(dc, BAR_X, BAR_Y, BAR_X + BAR_W, BAR_Y + BAR_H, 4, 4);
    SelectObject(dc, ob);
    fw = g_have ? (int)(BAR_W * ((float)pct / 100.0f)) : 0;
    if (fw > 0) {
        ob = SelectObject(dc, fill);
        RoundRect(dc, BAR_X, BAR_Y,
                  BAR_X + (fw < 6 ? 6 : fw), BAR_Y + BAR_H, 4, 4);
        SelectObject(dc, ob);
    }
    /* 圆点把手：明确提示「这条能点、能拖」 */
    if (g_have) {
        HBRUSH knob = CreateSolidBrush(RGB(196, 226, 255));
        cx = BAR_X + (int)(BAR_W * ((float)pct / 100.0f));
        ob = SelectObject(dc, knob);
        Ellipse(dc, cx - 5, BAR_Y + BAR_H / 2 - 5,
                    cx + 5, BAR_Y + BAR_H / 2 + 5);
        SelectObject(dc, ob);
        DeleteObject(knob);
    }

    {
        HPEN xp = CreatePen(PS_SOLID, 2, RGB(170, 176, 190));
        op = SelectObject(dc, xp);
        MoveToEx(dc, WIN_W - 24, 10, NULL); LineTo(dc, WIN_W - 15, 19);
        MoveToEx(dc, WIN_W - 15, 10, NULL); LineTo(dc, WIN_W - 24, 19);
        SelectObject(dc, op); DeleteObject(xp);
    }

    DeleteObject(pen); DeleteObject(fill); DeleteObject(line); DeleteObject(bg);
}

static BOOL InCloseBtn(int x, int y)
{
    return (x >= WIN_W - 30 && x <= WIN_W - 8 && y >= 4 && y <= 26);
}

/* ---------------- 窗口过程 ---------------- */
static LRESULT CALLBACK WndProc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    switch (m) {
    case WM_ERASEBKGND:
        return 1;

    case WM_PAINT: {
        PAINTSTRUCT ps; HDC dc, mem; HBITMAP bm; HGDIOBJ old; RECT rc;
        dc = BeginPaint(h, &ps);
        GetClientRect(h, &rc);
        mem = CreateCompatibleDC(dc);
        bm  = CreateCompatibleBitmap(dc, rc.right, rc.bottom);
        old = SelectObject(mem, bm);
        Draw(mem, &rc);
        BitBlt(dc, 0, 0, rc.right, rc.bottom, mem, 0, 0, SRCCOPY);
        SelectObject(mem, old);
        DeleteObject(bm); DeleteDC(mem);
        EndPaint(h, &ps);
        return 0;
    }

    case WM_APP_INIT:                  /* 消息泵已启动，此刻初始化 COM */
        VolInit();
        InvalidateRect(h, NULL, FALSE);
        SetTimer(h, 2, 300, NULL);     /* 慢启动复读 */
        SetTimer(h, 4, 900, NULL);
        SetTimer(h, 5, 2000, NULL);
        return 0;

    case WM_MOUSEWHEEL:
        /* 全局版所有滚轮统一由低级钩子转发成 WM_APP_WHEEL；
           窗口自己收到的这条必须忽略，否则鼠标在卡片内时一次滚动会
           被处理两次（变成每格 4%）。钩子装不上才退回窗口自己处理。 */
#ifndef GLOBAL_HOOK
        WheelDelta(GET_WHEEL_DELTA_WPARAM(w));
#else
        if (g_hook_failed) WheelDelta(GET_WHEEL_DELTA_WPARAM(w));
#endif
        return 0;

    case WM_APP_WHEEL:
        WheelDelta((int)(short)w);
        return 0;

    case WM_APP_VOLCHG:
        VolRead(); InvalidateRect(h, NULL, FALSE);
        return 0;

    case WM_APP_REFRESH:
        if (g_inited) VolRead();
        InvalidateRect(h, NULL, FALSE);
        SetForegroundWindow(h);
        g_ignore_until = GetTickCount() + 700;
        return 0;

    case WM_APP_OUTCLICK:
        SetTimer(h, 3, 90, NULL);
        return 0;

    case WM_NCHITTEST: {
        POINT pt;
        pt.x = GET_X_LPARAM(l); pt.y = GET_Y_LPARAM(l);
        ScreenToClient(h, &pt);
        /* 条区域与 × 区必须是 HTCLIENT，才能收到 WM_LBUTTONDOWN；
           其余区域仍返回 HTCAPTION，保留「拖动整个卡片」 */
        return (InCloseBtn(pt.x, pt.y) || InBar(pt.x, pt.y))
               ? HTCLIENT : HTCAPTION;
    }

    case WM_LBUTTONDOWN: {
        int x = GET_X_LPARAM(l), y = GET_Y_LPARAM(l);
        if (InCloseBtn(x, y)) {
            PostMessage(h, WM_CLOSE, 0, 0);
            return 0;
        }
        if (InBar(x, y)) {
            /* 单击即跳到该位置；按住不放进入拖动模式 */
            g_last_bar_pct = BarPctFromX(x);
            SetVolumePct(g_last_bar_pct);
            g_dragging = TRUE;
            SetCapture(h);
        }
        return 0;
    }

    case WM_MOUSEMOVE:
        if (g_dragging) {
            int p = BarPctFromX(GET_X_LPARAM(l));
            if (p != g_last_bar_pct) {   /* 百分比没变就不重复写 COM */
                g_last_bar_pct = p;
                SetVolumePct(p);
            }
        }
        return 0;

    case WM_LBUTTONUP:
        if (g_dragging) { g_dragging = FALSE; ReleaseCapture(); }
        return 0;

    case WM_CANCELMODE:
        if (g_dragging) { g_dragging = FALSE; ReleaseCapture(); }
        return DefWindowProcW(h, m, w, l);

    case WM_RBUTTONUP:
    case WM_NCRBUTTONUP:
        PostMessage(h, WM_CLOSE, 0, 0);
        return 0;

    case WM_KEYDOWN:
        if (w == VK_ESCAPE) PostMessage(h, WM_CLOSE, 0, 0);
        return 0;

    case WM_TIMER:
        if (w == 1) {
            KillTimer(h, 1);
            SetProcessWorkingSetSize(GetCurrentProcess(), (SIZE_T)-1, (SIZE_T)-1);
        } else if (w == 2 || w == 4 || w == 5 || w == 6) {
            KillTimer(h, (UINT)w);
            if (g_inited) {
                if (!g_have) VolRebind();
                else         VolRead();
            }
            InvalidateRect(h, NULL, FALSE);
        } else if (w == 3) {
            KillTimer(h, 3);
            if (!g_closing && (LONG)(GetTickCount() - g_ignore_until) >= 0)
                PostMessage(h, WM_CLOSE, 0, 0);
        }
        return 0;

    case WM_CLOSE:
        if (g_closing) return 0;
        g_closing = TRUE;
#ifdef GLOBAL_HOOK
        if (g_hook) { UnhookWindowsHookEx(g_hook); g_hook = NULL; }
#endif
        DestroyWindow(h);
        return 0;

    case WM_DESTROY:
        VolCleanup();
        DeleteObject(g_font_big); DeleteObject(g_font_small);
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

#ifdef GLOBAL_HOOK
static LRESULT CALLBACK LowLevelMouseProc(int code, WPARAM w, LPARAM l)
{
    if (code == HC_ACTION) {
        MSLLHOOKSTRUCT *s = (MSLLHOOKSTRUCT *)l;
        if (w == WM_MOUSEWHEEL) {
            PostMessageW(g_hwnd, WM_APP_WHEEL,
                        (WPARAM)(int)(short)GET_WHEEL_DELTA_WPARAM(s->mouseData), 0);
        } else if (w == WM_LBUTTONDOWN && g_hwnd && !g_closing) {
            RECT rc;
            GetWindowRect(g_hwnd, &rc);
            if (!PtInRect(&rc, s->pt))
                PostMessageW(g_hwnd, WM_APP_OUTCLICK, 0, 0);
        }
    }
    return CallNextHookEx(NULL, code, w, l);
}
#endif

/* ---------------- 入口 ---------------- */
int WINAPI WinMain(HINSTANCE hi, HINSTANCE hp, LPSTR cmd, int show)
{
    static WNDCLASSEXW wc;
    MSG  msg;
    RECT wa;
    POINT cur;
    HWND prev;
    HRGN rgn;
    int  x, y;
    (void)hi; (void)hp; (void)cmd; (void)show;

    prev = FindWindowW(WND_CLASS, NULL);
    if (prev) {
        PostMessage(prev, WM_APP_REFRESH, 0, 0);
        return 0;
    }

    wc.cbSize        = sizeof(wc);
    wc.style         = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc   = WndProc;
    wc.hInstance     = GetModuleHandleW(NULL);
    wc.hCursor       = LoadCursorW(NULL, (LPCWSTR)IDC_ARROW);
    wc.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1);
    wc.lpszClassName = WND_CLASS;
    if (!RegisterClassExW(&wc)) return 1;

    GetCursorPos(&cur);
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0);
    x = cur.x - 46;
    y = cur.y - 30;
    if (x < wa.left) x = wa.left;
    if (y < wa.top)  y = wa.top;
    if (x + WIN_W > wa.right)  x = wa.right  - WIN_W;
    if (y + WIN_H > wa.bottom) y = wa.bottom - WIN_H;

    g_hwnd = CreateWindowExW(
        WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_LAYERED,
        WND_CLASS, L"", WS_POPUP | WS_VISIBLE,
        x, y, WIN_W, WIN_H, NULL, NULL, wc.hInstance, NULL);
    if (!g_hwnd) return 1;

    rgn = CreateRoundRectRgn(0, 0, WIN_W + 1, WIN_H + 1, 14, 14);
    SetWindowRgn(g_hwnd, rgn, FALSE);
    SetLayeredWindowAttributes(g_hwnd, 0, 238, LWA_ALPHA);

    g_font_big = CreateFontW(28, 0, 0, 0, FW_BOLD, 0, 0, 0, DEFAULT_CHARSET,
        OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
        DEFAULT_PITCH | FF_DONTCARE, L"Microsoft YaHei UI");
    g_font_small = CreateFontW(12, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET,
        OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
        DEFAULT_PITCH | FF_DONTCARE, L"Microsoft YaHei UI");

    InvalidateRect(g_hwnd, NULL, FALSE);
    SetForegroundWindow(g_hwnd);
    SetFocus(g_hwnd);
    SetTimer(g_hwnd, 1, IDLE_MS, NULL);
    g_ignore_until = GetTickCount() + CLICK_GRACE;

    PostMessageW(g_hwnd, WM_APP_INIT, 0, 0);

#ifdef GLOBAL_HOOK
    g_hook = SetWindowsHookExW(WH_MOUSE_LL, LowLevelMouseProc,
                               GetModuleHandleW(NULL), 0);
    if (!g_hook) g_hook_failed = TRUE;   /* 退化为「仅卡片内滚轮可用」 */
#endif

    while (GetMessageW(&msg, NULL, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return 0;
}
