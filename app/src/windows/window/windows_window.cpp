#include "windows_platform.h"
#include "windows_capture.h"
#include "windows_dialog.h"
#include "windows_notification.h"
#include "windows_update.h"
#include "drawing_color.h"
#include "windows_renderer.h"
#include "windows_chrome.h"
#include "chrome_motion.h"
#include "terminal_drawing.h"
#include "terminal_font.h"
#include "window_visibility.h"
#include <windows.h>
#include <windowsx.h>
#include <shellapi.h>
#include <d2d1.h>
#include <dwrite.h>
#include <dwmapi.h>
#include <uxtheme.h>
#include <math.h>
#include <stdio.h>

static VexWindowCallbacks callbacks;
static HWND window;
static ID2D1Factory1* drawingFactory;
static IDWriteFactory* textFactory;
static WindowsRenderer renderer;
static uint64_t rendererGeneration, rendererDebugMessages;
static unsigned rendererRecoveryAttempts;
static bool rendererResetOnNextResize;
static uint32_t uiVerificationMode;
static UiRenderer* target;
static UiBrush uiBrush;
static UiBrush* brush = &uiBrush;
static IDWriteTextFormat* terminalFonts[4];
static TerminalLigatureMap terminalLigatures;
static IDWriteTextFormat* chromeFont;
static IDWriteTextFormat* notificationFont;
static IDWriteTextFormat* paneTitleFont;
static IDWriteTextFormat* chromeBoldFont;
static IDWriteTextFormat* badgeFont;
static constexpr bool roundCaps = true;
static float cellWidth, cellHeight, clientWidth, clientHeight;
static float terminalFontSize = 14.0f;
static float dpiScale = 1.0f;
static VexTabStripLayout tabs;
enum class FrameSchedule { none, posted, synchronized, output };
static FrameSchedule frameSchedule = FrameSchedule::none;
static bool firstOutput, firstFrame, startupCloaked;
static bool cursorWakeArmed;
static bool workspaceAnimationPending;
static bool renderingSuspended;
static bool windowCloaked;
static ULONGLONG frameDeadline;
static int platformError;
static LARGE_INTEGER startupCounter, counterFrequency;
static HANDLE outputFrameTimer;
static HMONITOR outputMonitor;
static LONGLONG outputFrameTicks, nextOutputFrame;
static uint16_t pendingSurrogate;
static DWORD clipboardSequence;
static unsigned clipboardRetries;
static bool clipboardListening;
static uint64_t clipboardUpdates, clipboardTextUpdates;
static DWORD clipboardOwnerPid, clipboardReadError;
static uint32_t clipboardToken;
static ULONGLONG copyCheckDeadline;
// Timer 4 belongs to terminal notifications; copy validation must not replace it.
static constexpr UINT_PTR copyCheckTimer = 6;
static constexpr UINT_PTR clipboardRetryTimer = 5;
static uint64_t paintCount;
static LARGE_INTEGER frameRequestCounter;
static UINT64 frameRequestDelayUs, sceneDurationUs;
static bool measureFrameTiming;
static int hoveredCaptionButton;
static int pressedCaptionButton;
enum class WorkspaceButton { none, sidebar, plus, shellPicker };
static WorkspaceButton pressedWorkspaceButton;
static bool hoveredNewTab;
static bool hoveredShellPicker;
static bool hoveredSidebarToggle, hoveredOverview;
static int hoveredCaptionSplit = -1;
static int hoveredTabIndex = -1;
static bool hoveredTabClose;
static bool trackingMouseLeave;
static float chromePointerX = -1, chromePointerY = -1;
static bool tooltipSuppressed;
// Updates own timers 7 and 9 on this HWND.
static constexpr UINT_PTR tooltipTimer = 10;
static_assert(tooltipTimer != windowsUpdateTimer && tooltipTimer != windowsUpdateNoticeTimer);
static double tooltipDeadline;
static void hideChromeTooltip() {
    tooltipSuppressed = true;
    if (tooltipDeadline) KillTimer(window, tooltipTimer);
    tooltipDeadline = 0;
    if (dismissWindowChromeTooltip()) vex_window_invalidate();
}
static void updateChromeTooltipPointer(float x, float y) {
    if (x == chromePointerX && y == chromePointerY) return;
    const bool changed = tooltipSuppressed || windowChromeTooltipPointer(x, y);
    chromePointerX = x; chromePointerY = y; tooltipSuppressed = false;
    if (changed) vex_window_invalidate();
}
enum class PointerCaptureState { none, armed, dragging, cancelled };
static PointerCaptureState pointerCaptureState = PointerCaptureState::none;
static uint32_t notificationMouseButtons;
static NotificationHit notificationPointer(float x, float y, bool click) {
    const auto transient = terminalNotificationPointer(x, y, click);
    const auto update = windowsUpdatePointer(x, y, click && transient == NotificationHit::none);
    return transient != NotificationHit::none ? transient : update;
}
static void setNotificationCursor(NotificationHit hit) {
    const bool clickable = hit == NotificationHit::action || hit == NotificationHit::close;
    SetCursor(LoadCursorW(nullptr, MAKEINTRESOURCEW(clickable ? 32649 : 32512)));
}
static VexUiMetrics uiMetrics = { 32, 6, 0, 5, 200, 6, 14, 22, 13, 8, 14.5 };
static VexChromePalette chromePalette = {
    0x202020, 0x202020, 0x424242, 0x17181f, 0x292929,
    0x343434, 0x5e5e5e, 0x313131,
    0xf5f5f5, 0xb8b8b8, 0xc4c4c4,
    true
};

HWND vex_native_window() { return window; }

template<class T> static void releaseCom(T*& object) {
    if (object) { object->Release(); object = nullptr; }
}
static float paneTitleFontSize = 0.0f;
static HRESULT configureChromeFormat(IDWriteTextFormat* fmt) {
    HRESULT hr = fmt->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    if (FAILED(hr)) return hr;
    IDWriteInlineObject* ellipsis = nullptr;
    hr = textFactory->CreateEllipsisTrimmingSign(fmt, &ellipsis);
    DWRITE_TRIMMING trimming = {}; trimming.granularity = DWRITE_TRIMMING_GRANULARITY_CHARACTER;
    if (SUCCEEDED(hr)) hr = fmt->SetTrimming(&trimming, ellipsis);
    releaseCom(ellipsis);
    return hr;
}
// Rebuilds the caption format at the density's size; the previous format stays valid until the swap.
static HRESULT createPaneTitleFont(float size) {
    IDWriteTextFormat* fmt = nullptr;
    HRESULT hr = textFactory->CreateTextFormat(L"Segoe UI", nullptr, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, size, L"en-us", &fmt);
    if (SUCCEEDED(hr)) hr = configureChromeFormat(fmt);
    if (FAILED(hr)) { releaseCom(fmt); return hr; }
    releaseCom(paneTitleFont);
    paneTitleFont = fmt;
    paneTitleFontSize = size;
    return S_OK;
}
extern "C" void vex_window_set_ui_metrics(VexUiMetrics metrics) {
    uiMetrics = metrics;
    // Before window creation the factory is absent; startup builds the caption at uiMetrics.header_title_size.
    if (textFactory && paneTitleFont && metrics.header_title_size != paneTitleFontSize) createPaneTitleFont(metrics.header_title_size);
    vex_window_invalidate();
}
static VexPaneRect plusButton() { return { tabs.plus_x, 7, 24, 30 }; }
static bool canAddTab() { return tabs.count > 0 && tabs.count < 8; }
static VexPaneRect shellPickerButton() { return { tabs.plus_x + 24, 7, 18, 30 }; }
static WorkspaceButton hitWorkspaceButton(float x, float y) {
    if (!tabs.count) return WorkspaceButton::none;
    if (chromeContains(tabs.toggle, x, y)) return WorkspaceButton::sidebar;
    if (canAddTab() && chromeContains(plusButton(), x, y)) return WorkspaceButton::plus;
    if (canAddTab() && chromeContains(shellPickerButton(), x, y)) return WorkspaceButton::shellPicker;
    return WorkspaceButton::none;
}
static void clearWorkspacePress(HWND hwnd) {
    if (pressedWorkspaceButton == WorkspaceButton::none) return;
    pressedWorkspaceButton = WorkspaceButton::none;
    if (GetCapture() == hwnd) ReleaseCapture();
    vex_window_invalidate();
}
static VexPaneRect overviewButton() { return { tabs.plus_x - 31, 7, tabs.sidebar_width > 0 ? 28.0f : 0.0f, 30 }; }
static VexPaneRect splitButton(unsigned index) {
    return { tabs.plus_x - 56 + index * 28, 7, tabs.single_pane && tabs.sidebar_width == 0 ? 28.0f : 0.0f, 30 };
}
static int hitCaptionSplit(float x, float y) {
    for (unsigned i = 0; i < 2; ++i) if (chromeContains(splitButton(i), x, y)) return (int)i;
    return -1;
}
struct ChromeTabHit { int index = -1; bool close = false; };
static bool animateSidebarSlide, overviewLeftPress;
static bool overviewOwnsPoint(float y) {
    return y >= 44 && callbacks.tab_overview_open && callbacks.tab_overview_open(callbacks.context);
}
static ChromeTabHit hitChromeTab(float x, float y) {
    if (!tabs.horizontal && (animateSidebarSlide || overviewOwnsPoint(y))) return {};
    if (tabs.horizontal ? x >= tabs.plus_x || y >= 44 : x >= tabs.sidebar_width || y < 44) return {};
    for (uint32_t i = tabs.count; i-- > 0;) {
        const auto row = interactiveChromeTabRow(tabs, i, clientWidth);
        if (chromeContains(row, x, y)) return { (int)i, x >= row.x + row.width - 22 };
    }
    return {};
}
extern "C" int vex_window_hit_tab(float x, float y) {
    const auto hit = hitChromeTab(x, y);
    return hit.index < 0 ? -1 : hit.index * 2 + hit.close;
}
static ChromeMotion sidebarGlyphMotion, sidebarSlide;
static VexTabStripLayout sidebarTransitionLayout;
static bool animateSidebarGlyph;
static bool pointerSidebarToggle;
extern "C" void vex_window_tab_strip(VexTabStripLayout layout) {
    if (tabs.horizontal != layout.horizontal || tabs.sidebar_width != layout.sidebar_width || tabs.plus_x != layout.plus_x) {
        // Compact applies the new geometry in one frame instead of painting a second sliding sidebar.
        const bool slide = uiMetrics.pane_gap != 0 && pointerSidebarToggle && (tabs.sidebar_width == 0) != (layout.sidebar_width == 0);
        if (slide && tabs.sidebar_width > 0) sidebarTransitionLayout = tabs;
        animateSidebarSlide = animateSidebarGlyph = slide;
        clearWorkspacePress(window);
    }
    tabs = layout;
}
static bool dwmBorderSupported;
static bool dwmBackdropSupported;
static ChromeMotion newTabHoverMotion(ChromeMotion::hoverDurationMs);
static ChromeMotion shellPickerHoverMotion(ChromeMotion::hoverDurationMs);
static ChromeMotion captionHoverMotion[3] = { ChromeMotion::hoverDurationMs, ChromeMotion::hoverDurationMs, ChromeMotion::hoverDurationMs };
static ChromeMotion sidebarToggleHoverMotion(ChromeMotion::hoverDurationMs);
static ChromeMotion overviewHoverMotion(ChromeMotion::hoverDurationMs);
static ChromeMotion captionSplitHoverMotion[2] = { ChromeMotion::hoverDurationMs, ChromeMotion::hoverDurationMs };
static bool topChromeAnimationPending;
static bool selftestEnabled();
static void suppressNativeNonClientCaption(HWND hwnd) {
    WTA_OPTIONS options = {
        WTNCA_NODRAWCAPTION | WTNCA_NODRAWICON | WTNCA_NOSYSMENU | WTNCA_NOMIRRORHELP,
        WTNCA_NODRAWCAPTION | WTNCA_NODRAWICON | WTNCA_NOSYSMENU | WTNCA_NOMIRRORHELP,
    };
    SetWindowThemeAttribute(hwnd, WTA_NONCLIENT, &options, sizeof(options));
    // Prime the standard system menu handle before clearing WS_SYSMENU so DWM's
    // CTopLevelWindow collapses its native caption-button visuals over translucent Mica.
    GetSystemMenu(hwnd, FALSE);
    if (!selftestEnabled()) {
        const LONG_PTR style = GetWindowLongPtrW(hwnd, GWL_STYLE);
        if (style & WS_SYSMENU) SetWindowLongPtrW(hwnd, GWL_STYLE, style & ~static_cast<LONG_PTR>(WS_SYSMENU));
    }
}
static void showWindowSystemMenu(HWND hwnd, int x, int y) {
    HMENU menu = GetSystemMenu(hwnd, FALSE);
    if (!menu) return;
    const bool zoomed = IsZoomed(hwnd) != FALSE;
    EnableMenuItem(menu, SC_RESTORE, MF_BYCOMMAND | (zoomed ? MF_ENABLED : MF_GRAYED));
    EnableMenuItem(menu, SC_MOVE, MF_BYCOMMAND | (zoomed ? MF_GRAYED : MF_ENABLED));
    EnableMenuItem(menu, SC_SIZE, MF_BYCOMMAND | (zoomed ? MF_GRAYED : MF_ENABLED));
    EnableMenuItem(menu, SC_MINIMIZE, MF_BYCOMMAND | MF_ENABLED);
    EnableMenuItem(menu, SC_MAXIMIZE, MF_BYCOMMAND | (zoomed ? MF_GRAYED : MF_ENABLED));
    EnableMenuItem(menu, SC_CLOSE, MF_BYCOMMAND | MF_ENABLED);
    SetMenuDefaultItem(menu, zoomed ? SC_RESTORE : SC_MAXIMIZE, FALSE);
    const int cmd = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, x, y, 0, hwnd, nullptr);
    if (cmd) SendMessageW(hwnd, WM_SYSCOMMAND, static_cast<WPARAM>(cmd), 0);
}
static void applyWindowFrameTheme() {
    if (!IsWindow(window)) return;
    suppressNativeNonClientCaption(window);
    BOOL dark = chromePalette.is_dark ? TRUE : FALSE;
    DwmSetWindowAttribute(window, 20, &dark, sizeof(dark));
    const uint32_t frameRgb = chromePalette.is_dark ? chromePalette.border : chromePalette.active_tab_border;
    COLORREF border = RGB((frameRgb >> 16) & 255, (frameRgb >> 8) & 255, frameRgb & 255);
    dwmBorderSupported = SUCCEEDED(DwmSetWindowAttribute(window, 34, &border, sizeof(border)));
    if (!selftestEnabled()) {
        DWORD backdrop = 4; // DWMSBT_TABBEDWINDOW (Mica Alt)
        dwmBackdropSupported = SUCCEEDED(DwmSetWindowAttribute(window, 38, &backdrop, sizeof(backdrop)));
        if (!dwmBackdropSupported) {
            backdrop = 2; // DWMSBT_MAINWINDOW (Mica)
            dwmBackdropSupported = SUCCEEDED(DwmSetWindowAttribute(window, 38, &backdrop, sizeof(backdrop)));
        }
    }
    if (dwmBackdropSupported) {
        COLORREF none = 0xFFFFFFFE; // DWMWA_COLOR_NONE lets the system backdrop shine through.
        DwmSetWindowAttribute(window, 35, &none, sizeof(none));
        // Extend from the bottom with a zero top margin so DWM covers the window with Mica
        // without unclipping its native top caption bar or caption buttons.
        MARGINS margins = { 0, 0, 0, 0x7fff };
        DwmExtendFrameIntoClientArea(window, &margins);
    } else {
        COLORREF caption = RGB((chromePalette.titlebar_bg >> 16) & 255, (chromePalette.titlebar_bg >> 8) & 255, chromePalette.titlebar_bg & 255);
        DwmSetWindowAttribute(window, 35, &caption, sizeof(caption));
        MARGINS margins = { 0, 0, 0, 1 };
        DwmExtendFrameIntoClientArea(window, &margins);
    }
}
extern "C" void vex_window_set_chrome_palette(VexChromePalette palette) {
    bool frameChanged = chromePalette.is_dark != palette.is_dark ||
        chromePalette.border != palette.border ||
        chromePalette.active_tab_border != palette.active_tab_border ||
        chromePalette.titlebar_bg != palette.titlebar_bg;
    chromePalette = palette;
    if (frameChanged) applyWindowFrameTheme();
    vex_window_invalidate();
}

static void startupMilestone(const char* milestone) {
    LARGE_INTEGER now; QueryPerformanceCounter(&now);
    char line[180];
    snprintf(line, sizeof(line), "Vex native %s: %.3f ms\n", milestone,
        1000.0 * (now.QuadPart - startupCounter.QuadPart) / counterFrequency.QuadPart);
    OutputDebugStringA(line);
    wchar_t path[MAX_PATH];
    DWORD length = GetEnvironmentVariableW(L"VEX_NATIVE_METRICS", path, MAX_PATH);
    if (length > 0 && length < MAX_PATH) {
        HANDLE file = CreateFileW(path, FILE_APPEND_DATA, FILE_SHARE_READ, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file != INVALID_HANDLE_VALUE) {
            DWORD written; WriteFile(file, line, (DWORD)strlen(line), &written, nullptr); CloseHandle(file);
        }
    }
}
static bool selftestEnabled() {
    wchar_t enabled[2];
    return GetEnvironmentVariableW(L"VEX_NATIVE_SELFTEST", enabled, 2) == 1 && enabled[0] == L'1';
}
static bool forceWarpEnabled() {
    wchar_t warp[2];
    return selftestEnabled() && GetEnvironmentVariableW(L"VEX_NATIVE_WARP", warp, 2) == 1 && warp[0] == L'1';
}
static bool rendererPrepareStarted = false;
static HRESULT rendererPrepareResult = S_OK;
extern "C" void vex_window_prepare_renderer() {
    if (rendererPrepareStarted) return;
    rendererPrepareStarted = true;
    rendererPrepareResult = renderer.prepareDeviceAsync(forceWarpEnabled());
}
static HRESULT releaseRenderer() {
    renderer.finishDevicePreparation();
    target = nullptr;
    rendererDebugMessages += renderer.debugErrorCount();
    rendererPrepareStarted = false;
    rendererPrepareResult = S_OK;
    return renderer.shutdown();
}
static void rendererFault(HRESULT result) {
    if (WindowsRenderer::deviceLost(result) && rendererRecoveryAttempts < 3) {
        rendererRecoveryAttempts++;
        HRESULT shutdown = releaseRenderer();
        if (SUCCEEDED(shutdown) || WindowsRenderer::deviceLost(shutdown)) {
            InvalidateRect(window, nullptr, FALSE);
            return;
        }
        result = shutdown;
    }
    platformError = (int)result;
    DestroyWindow(window);
}
static HRESULT createRenderTarget() {
    if (!renderer.ready()) {
        if (!firstFrame) startupMilestone("renderer begin");
        HRESULT result = renderer.initialize(window, drawingFactory, forceWarpEnabled(), firstFrame ? nullptr : startupMilestone, dwmBackdropSupported && !selftestEnabled());
        if (SUCCEEDED(result) && !firstFrame) startupMilestone("renderer ready");
        if (FAILED(result)) return result;
        rendererGeneration++;
    }
    target = renderer.drawingTarget();
    return S_OK;
}
static HRESULT resizeRenderer(UINT width, UINT height, float dpi) {
    if (rendererResetOnNextResize) {
        rendererResetOnNextResize = false;
        return DXGI_ERROR_DEVICE_RESET;
    }
    return renderer.resize(width, height, dpi);
}
static void updateOutputCadence() {
    HMONITOR monitor = MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST);
    if (monitor == outputMonitor && outputFrameTicks) return;
    outputMonitor = monitor;
    MONITORINFOEXW info = {}; info.cbSize = sizeof(info);
    DEVMODEW mode = {}; mode.dmSize = sizeof(mode);
    UINT refresh = 60;
    if (GetMonitorInfoW(monitor, &info) && EnumDisplaySettingsW(info.szDevice, ENUM_CURRENT_SETTINGS, &mode) &&
        mode.dmDisplayFrequency >= 24 && mode.dmDisplayFrequency <= 1000) refresh = mode.dmDisplayFrequency;
    outputFrameTicks = counterFrequency.QuadPart / refresh;
}
static void updateWindowMetrics() {
    updateOutputCadence();
    RECT bounds;
    if (!GetClientRect(window, &bounds)) return;
    const float scale = GetDpiForWindow(window) / 96.0f;
    dpiScale = scale > 0.0f ? scale : 1.0f;
    clientWidth = bounds.right / dpiScale;
    clientHeight = bounds.bottom / dpiScale;
    struct Metrics { LONG width, height; float scale, cellWidth, cellHeight; };
    static Metrics previous = {};
    const Metrics next = { bounds.right, bounds.bottom, scale, cellWidth, cellHeight };
    // Frame setup, ShowWindow and DPI changes can report the same grid more than once.
    if (previous.width == next.width && previous.height == next.height && previous.scale == next.scale &&
        previous.cellWidth == next.cellWidth && previous.cellHeight == next.cellHeight) return;
    previous = next;
    callbacks.resize(callbacks.context, clientWidth, clientHeight, cellWidth, cellHeight, scale);
}
static void cancelScheduledFrame() {
    if (frameSchedule == FrameSchedule::none) return;
    KillTimer(window, 1);
    if (outputFrameTimer) CancelWaitableTimer(outputFrameTimer);
    frameSchedule = FrameSchedule::none;
}
static bool refreshRenderVisibility(bool checkCloaking = false) {
    // Query DWM on visibility events/maintenance, never for every PTY output packet.
    if (checkCloaking && firstFrame) {
        DWORD cloaked = 0;
        windowCloaked = SUCCEEDED(DwmGetWindowAttribute(window, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked;
    }
    if (!windowCanRender(window, !firstFrame, windowCloaked)) {
        cancelScheduledFrame();
        if (!renderingSuspended) {
            renderingSuspended = true;
            callbacks.cursor_activity(callbacks.context, false);
        }
        return false;
    }
    if (renderingSuspended) {
        renderingSuspended = false;
        nextOutputFrame = 0;
        callbacks.cursor_activity(callbacks.context, GetFocus() == window);
        // Changes received while asleep are represented by one fresh snapshot on wake.
        InvalidateRect(window, nullptr, FALSE);
    }
    return true;
}
static void renderScheduledFrame() {
    cancelScheduledFrame();
    if (!refreshRenderVisibility()) return;
    InvalidateRect(window, nullptr, FALSE); UpdateWindow(window);
}
// Called during paint; the next frame uses the same monitor-paced scheduler as chrome.
extern "C" void vex_window_request_animation_frame() { workspaceAnimationPending = true; }
extern "C" void vex_window_invalidate() {
    if (!IsWindow(window) || !refreshRenderVisibility()) return;
    ULONGLONG now = GetTickCount64();
    if (frameSchedule != FrameSchedule::posted) {
        frameDeadline = now + 8;
        KillTimer(window, 1);
        if (outputFrameTimer) CancelWaitableTimer(outputFrameTimer);
        frameSchedule = FrameSchedule::posted;
        // A posted frame coalesces queued changes without Win32 timer-resolution input delay.
        if (!PostMessageW(window, WM_APP + 10, 0, 0)) { platformError = (int)GetLastError(); DestroyWindow(window); }
    } else if (now >= frameDeadline) renderScheduledFrame();
}
static void invalidateOutputFrame() {
    if (!IsWindow(window) || !refreshRenderVisibility()) return;
    if (frameSchedule == FrameSchedule::posted || frameSchedule == FrameSchedule::synchronized) {
        vex_window_invalidate();
        return;
    }
    LARGE_INTEGER now; QueryPerformanceCounter(&now);
    if (now.QuadPart >= nextOutputFrame) {
        if (frameSchedule == FrameSchedule::output) renderScheduledFrame();
        else vex_window_invalidate();
        return;
    }
    if (frameSchedule == FrameSchedule::output) return;
    // Isolated output stays immediate. Only a sustained stream is paced to the current monitor.
    if (!outputFrameTimer) outputFrameTimer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    if (!outputFrameTimer) { vex_window_invalidate(); return; }
    LARGE_INTEGER due;
    due.QuadPart = -((nextOutputFrame - now.QuadPart) * 10000000 / counterFrequency.QuadPart + 1);
    if (!SetWaitableTimer(outputFrameTimer, &due, 0, nullptr, nullptr, FALSE)) { vex_window_invalidate(); return; }
    frameDeadline = GetTickCount64() + (ULONGLONG)((-due.QuadPart + 9999) / 10000);
    frameSchedule = FrameSchedule::output;
}

static bool dispatchingPtyOutput, ptyAcksDeferred;

static bool isPtyOutput(const MSG& message) {
    return message.hwnd == window && message.message == WM_APP + 1;
}

static BOOL nextWindowMessage(MSG& message) {
    for (;;) {
        if (!ptyAcksDeferred) {
            // Sent messages can arm/cancel the timer while PeekMessage dispatches them, even without queued input.
            const bool outputPending = frameSchedule == FrameSchedule::output;
            const DWORD status = MsgWaitForMultipleObjectsEx(outputPending ? 1 : 0, outputPending ? &outputFrameTimer : nullptr,
                INFINITE, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
            if (status == WAIT_FAILED) return -1;
            if (outputPending && status == WAIT_OBJECT_0) {
                if (frameSchedule == FrameSchedule::output) renderScheduledFrame();
                continue;
            }
        }
        const bool received = PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE);
        // Never sleep with a withheld ack. Stop at the first other message (which may enter a nested loop).
        if (ptyAcksDeferred && (!received || !isPtyOutput(message))) {
            vex_pty_release_output_acks();
            ptyAcksDeferred = false;
        }
        if (received) return message.message == WM_QUIT ? 0 : 1;
    }
}

extern "C" void vex_window_defer_synchronized() {
    if (!IsWindow(window) || !refreshRenderVisibility()) return;
    ULONGLONG now = GetTickCount64();
    if (frameSchedule != FrameSchedule::synchronized) {
        frameDeadline = now + 100;
        if (outputFrameTimer) CancelWaitableTimer(outputFrameTimer);
        if (!SetTimer(window, 1, 100, nullptr)) { platformError = (int)GetLastError(); DestroyWindow(window); }
        else frameSchedule = FrameSchedule::synchronized;
    } else if (now >= frameDeadline) renderScheduledFrame();
}
extern "C" void vex_window_close() { if (IsWindow(window)) PostMessageW(window, WM_CLOSE, 1, 0); }
extern "C" uint64_t vex_window_paint_count() { return paintCount; }
extern "C" bool vex_window_cursor_wake_armed() { return cursorWakeArmed; }
static bool motionPreferenceKnown = false, motionEnabled = false;
extern "C" bool vex_window_animations_enabled() {
    if (!motionPreferenceKnown) {
        BOOL enabled = FALSE;
        motionEnabled = SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &enabled, 0) && enabled;
        motionPreferenceKnown = true;
    }
    return motionEnabled;
}
extern "C" uint32_t vex_window_wheel_scroll_lines() {
    UINT lines = 3;
    SystemParametersInfoW(SPI_GETWHEELSCROLLLINES, 0, &lines, 0);
    return lines;
}
extern "C" int vex_window_schedule_cursor_wake(uint32_t delay_ms) {
    if (delay_ms > 60000) return ERROR_INVALID_PARAMETER;
    if (cursorWakeArmed && IsWindow(window)) KillTimer(window, 3);
    cursorWakeArmed = false;
    if (!delay_ms) return 0;
    if (!IsWindow(window)) return ERROR_INVALID_WINDOW_HANDLE;
    if (!SetTimer(window, 3, delay_ms, nullptr)) {
        DWORD error = GetLastError();
        return (int)(error ? error : ERROR_NOT_ENOUGH_MEMORY);
    }
    cursorWakeArmed = true;
    return 0;
}

static void drawWorkspaceCaptionControls(double timeMs, bool animate) {
    if (!tabs.count) return;
    const auto pill = [](VexPaneRect button, float hover) {
        if (hover <= 0.004f) return;
        brush->SetColor(rgb(chromePalette.inactive_tab_hover_bg, hover));
        target->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(button.x, button.y, button.x + button.width, button.y + button.height), 6, 6), brush);
    };
    const float y = 22;
    if (!tabs.horizontal) {
        const float x = tabs.toggle.x + tabs.toggle.width / 2;
        const bool pressed = hoveredSidebarToggle && pressedWorkspaceButton == WorkspaceButton::sidebar;
        const float toggleHover = sidebarToggleHoverMotion.update(hoveredSidebarToggle ? 1.0f : 0.0f, timeMs, animate);
        topChromeAnimationPending |= sidebarToggleHoverMotion.pending(timeMs);
        pill(tabs.toggle, toggleHover);
        brush->SetColor(rgb(toggleHover > 0.5f ? chromePalette.text_primary : chromePalette.text_muted, pressed ? 0.68f : 0.78f + 0.22f * toggleHover));
        const float expanded = sidebarGlyphMotion.update(tabs.sidebar_width > 0 ? 1.0f : 0.0f, timeMs, animate && animateSidebarGlyph);
        animateSidebarGlyph = sidebarGlyphMotion.pending(timeMs);
        topChromeAnimationPending |= animateSidebarGlyph;
        target->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(x - 7, y - 5, x + 7, y + 5), 2, 2), brush, 1.2f);
        brush->SetColor(rgb(toggleHover > 0.5f ? chromePalette.text_primary : chromePalette.text_muted, 0.42f + expanded * 0.58f));
        target->DrawLine(D2D1::Point2F(x - 4 + expanded * 2, y - 4.5f), D2D1::Point2F(x - 4 + expanded * 2, y + 4.5f), brush, 1.2f);
        offerWindowChromeShortcut(tabs.sidebar_width > 0 ? L"Hide sidebar   Ctrl + Shift + B" : L"Show sidebar   Ctrl + Shift + B", tabs.toggle);
        const auto overview = overviewButton();
        if (overview.width > 0) {
            const float ovHover = overviewHoverMotion.update(hoveredOverview ? 1.0f : 0.0f, timeMs, animate);
            topChromeAnimationPending |= overviewHoverMotion.pending(timeMs);
            pill(overview, ovHover);
            brush->SetColor(rgb(ovHover > 0.5f ? chromePalette.text_primary : chromePalette.text_muted, 0.78f + 0.22f * ovHover));
            const float cx = overview.x + overview.width / 2;
            target->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(cx, y), 7, 4), brush, 1.2f);
            target->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, y), 1.7f, 1.7f), brush);
            offerWindowChromeShortcut(L"Tab overview   Ctrl + Shift + Space", overview);
        }
    }
    if (tabs.single_pane && tabs.sidebar_width == 0) for (unsigned i = 0; i < 2; ++i) {
        const auto button = splitButton(i);
        const bool hot = hoveredCaptionSplit == (int)i;
        const float splitHover = captionSplitHoverMotion[i].update(hot ? 1.0f : 0.0f, timeMs, animate);
        topChromeAnimationPending |= captionSplitHoverMotion[i].pending(timeMs);
        pill(button, splitHover);
        brush->SetColor(rgb(splitHover > 0.5f ? chromePalette.text_primary : chromePalette.text_muted, 0.78f + 0.22f * splitHover));
        const float cx = button.x + button.width / 2;
        target->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(cx - 7, y - 5, cx + 7, y + 5), 1.5f, 1.5f), brush, 1.2f);
        if (i == 0) target->DrawLine(D2D1::Point2F(cx, y - 4.5f), D2D1::Point2F(cx, y + 4.5f), brush, 1.2f);
        else target->DrawLine(D2D1::Point2F(cx - 6.5f, y), D2D1::Point2F(cx + 6.5f, y), brush, 1.2f);
        offerWindowChromeShortcut(i == 0 ? L"Split right   Ctrl + Shift + R" : L"Split down   Ctrl + Shift + D", button);
    }
}

static void drawNewTabButton(double timeMs, bool animate) {
    const float by = 8.0f;
    const float bx = tabs.plus_x + 1.0f;
    const float sx = tabs.plus_x + 24.0f;
    const bool enabled = canAddTab();
    const float plusHover = newTabHoverMotion.update((enabled && hoveredNewTab) ? 1.0f : 0.0f, timeMs, animate);
    const float pickerHover = shellPickerHoverMotion.update((enabled && hoveredShellPicker) ? 1.0f : 0.0f, timeMs, animate);
    if (newTabHoverMotion.pending(timeMs) || shellPickerHoverMotion.pending(timeMs)) topChromeAnimationPending = true;
    const float groupHover = uiMetrics.pane_gap == 0 ? 0.0f : fmaxf(plusHover, pickerHover);
    if (groupHover > 0.004f) {
        const D2D1_ROUNDED_RECT groupRect = D2D1::RoundedRect(D2D1::RectF(bx, by, sx + 15.0f, by + 28.0f), 6.5f, 6.5f);
        brush->SetColor(rgb(chromePalette.active_tab_bg, (chromePalette.is_dark ? 0.42f : 0.54f) * groupHover));
        target->FillRoundedRectangle(groupRect, brush);
        brush->SetColor(rgb(chromePalette.border, (chromePalette.is_dark ? 0.52f : 0.44f) * groupHover));
        target->DrawRoundedRectangle(groupRect, brush, 1.0f);
    }
    const bool plusPressed = hoveredNewTab && pressedWorkspaceButton == WorkspaceButton::plus;
    if (plusPressed || plusHover > 0.004f) {
        brush->SetColor(rgb(plusPressed ? chromePalette.active_tab_bg : chromePalette.inactive_tab_hover_bg, plusPressed ? 1.0f : plusHover));
        target->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(bx + 1.0f, by + 1.0f, bx + 22.0f, by + 27.0f), 5.5f, 5.5f), brush);
    }
    const float cx = bx + 11.5f;
    const float cy = by + 14.0f;
    brush->SetColor(rgb(enabled ? (plusHover > 0.5f ? chromePalette.text_primary : chromePalette.text_muted) : chromePalette.text_muted,
        enabled ? (0.72f + 0.28f * plusHover) : 0.35f));
    target->DrawLine(D2D1::Point2F(cx - 4.2f, cy), D2D1::Point2F(cx + 4.2f, cy), brush, 1.25f, roundCaps);
    target->DrawLine(D2D1::Point2F(cx, cy - 4.2f), D2D1::Point2F(cx, cy + 4.2f), brush, 1.25f, roundCaps);

    if (groupHover > 0.004f) {
        brush->SetColor(rgb(chromePalette.border, 0.45f * groupHover));
        target->FillRectangle(D2D1::RectF(sx - 0.5f, by + 6.0f, sx + 0.5f, by + 22.0f), brush);
    }

    const bool pickerPressed = hoveredShellPicker && pressedWorkspaceButton == WorkspaceButton::shellPicker;
    if (pickerPressed || pickerHover > 0.004f) {
        brush->SetColor(rgb(pickerPressed ? chromePalette.active_tab_bg : chromePalette.inactive_tab_hover_bg, pickerPressed ? 1.0f : pickerHover));
        target->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(sx + 0.5f, by + 1.0f, sx + 14.0f, by + 27.0f), 5.0f, 5.0f), brush);
    }
    const float scx = sx + 7.2f;
    brush->SetColor(rgb(pickerHover > 0.5f ? chromePalette.text_primary : chromePalette.text_muted, enabled ? (0.65f + 0.35f * pickerHover) : 0.35f));
    target->DrawLine(D2D1::Point2F(scx - 2.8f, cy - 1.3f), D2D1::Point2F(scx, cy + 1.6f), brush, 1.2f, roundCaps);
    target->DrawLine(D2D1::Point2F(scx, cy + 1.6f), D2D1::Point2F(scx + 2.8f, cy - 1.3f), brush, 1.2f, roundCaps);
}

static void drawCaptionButtons(double timeMs, bool animate) {
    const float baseLeft = clientWidth - 120.0f;
    // Minimize button (button 1)
    {
        const float left = baseLeft;
        const bool hot = pressedCaptionButton == 1 || hoveredCaptionButton == 1;
        const float hover = captionHoverMotion[0].update(hot ? 1.0f : 0.0f, timeMs, animate);
        if (captionHoverMotion[0].pending(timeMs)) topChromeAnimationPending = true;
        if (hover > 0.004f) {
            brush->SetColor(rgb(pressedCaptionButton == 1 ? chromePalette.active_tab_bg : chromePalette.inactive_tab_hover_bg, hover));
            target->FillRectangle(D2D1::RectF(left, 0.0f, left + 40.0f, 43.0f), brush);
        }
        const float cx = left + 20.0f, cy = 21.5f;
        brush->SetColor(rgb(hover > 0.5f ? chromePalette.text_primary : chromePalette.text_muted, 0.78f + 0.22f * hover));
        target->DrawLine(D2D1::Point2F(cx - 4.8f, cy), D2D1::Point2F(cx + 4.8f, cy), brush, 1.1f, roundCaps);
    }
    // Maximize / Restore button (button 2)
    {
        const float left = baseLeft + 40.0f;
        const bool hot = pressedCaptionButton == 2 || hoveredCaptionButton == 2;
        const float hover = captionHoverMotion[1].update(hot ? 1.0f : 0.0f, timeMs, animate);
        if (captionHoverMotion[1].pending(timeMs)) topChromeAnimationPending = true;
        if (hover > 0.004f) {
            brush->SetColor(rgb(pressedCaptionButton == 2 ? chromePalette.active_tab_bg : chromePalette.inactive_tab_hover_bg, hover));
            target->FillRectangle(D2D1::RectF(left, 0.0f, left + 40.0f, 43.0f), brush);
        }
        const float cx = left + 20.0f, cy = 21.5f;
        brush->SetColor(rgb(hover > 0.5f ? chromePalette.text_primary : chromePalette.text_muted, 0.78f + 0.22f * hover));
        if (IsZoomed(window)) {
            target->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(cx - 4.8f, cy - 1.8f, cx + 2.2f, cy + 5.0f), 1.4f, 1.4f), brush, 1.1f);
            target->DrawLine(D2D1::Point2F(cx - 2.0f, cy - 1.8f), D2D1::Point2F(cx - 2.0f, cy - 4.6f), brush, 1.1f, roundCaps);
            target->DrawLine(D2D1::Point2F(cx - 2.0f, cy - 4.6f), D2D1::Point2F(cx + 4.6f, cy - 4.6f), brush, 1.1f, roundCaps);
            target->DrawLine(D2D1::Point2F(cx + 4.6f, cy - 4.6f), D2D1::Point2F(cx + 4.6f, cy + 2.0f), brush, 1.1f, roundCaps);
            target->DrawLine(D2D1::Point2F(cx + 2.2f, cy + 2.0f), D2D1::Point2F(cx + 4.6f, cy + 2.0f), brush, 1.1f, roundCaps);
        } else {
            target->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(cx - 4.6f, cy - 4.6f, cx + 4.6f, cy + 4.6f), 1.5f, 1.5f), brush, 1.1f);
        }
    }
    // Close button (button 3)
    {
        const float left = baseLeft + 80.0f;
        const bool hot = pressedCaptionButton == 3 || hoveredCaptionButton == 3;
        const float hover = captionHoverMotion[2].update(hot ? 1.0f : 0.0f, timeMs, animate);
        if (captionHoverMotion[2].pending(timeMs)) topChromeAnimationPending = true;
        if (hover > 0.004f) {
            brush->SetColor(rgb(pressedCaptionButton == 3 ? 0xf1707a : 0xe81123, hover));
            target->FillRectangle(D2D1::RectF(left, 0.0f, left + 40.0f, 43.0f), brush);
        }
        const float cx = left + 20.0f, cy = 21.5f;
        brush->SetColor(rgb(hover > 0.5f ? 0xffffff : chromePalette.text_muted, 0.78f + 0.22f * hover));
        target->DrawLine(D2D1::Point2F(cx - 4.4f, cy - 4.4f), D2D1::Point2F(cx + 4.4f, cy + 4.4f), brush, 1.15f, roundCaps);
        target->DrawLine(D2D1::Point2F(cx + 4.4f, cy - 4.4f), D2D1::Point2F(cx - 4.4f, cy + 4.4f), brush, 1.15f, roundCaps);
    }
}

static void renderUiVerificationScene() {
    const float unit = target->GetSize().width / renderer.width();
    const auto rect = [unit](float l, float t, float r, float b) { return D2D1::RectF(l * unit, t * unit, r * unit, b * unit); };
    const auto point = [unit](float x, float y) { return D2D1::Point2F(x * unit, y * unit); };
    UiBrush paint;
    target->Clear(rgb(0x101010));
    paint.SetColor(rgb(0xff0000));
    target->FillRoundedRectangle(D2D1::RoundedRect(rect(20, 60, 180, 130), 16 * unit, 16 * unit), &paint);
    paint.SetColor(rgb(0x0000ff));
    target->DrawRoundedRectangle(D2D1::RoundedRect(rect(220, 60, 380, 130), 16 * unit, 16 * unit), &paint, 4 * unit);
    paint.SetColor(rgb(0x00ff00));
    target->DrawLine(point(20, 160), point(180, 180), &paint, 8 * unit, true);
    paint.SetColor(rgb(0xffcc00));
    target->FillEllipse(D2D1::Ellipse(point(260, 180), 40 * unit, 20 * unit), &paint);
    paint.SetColor(rgb(0x0000ff));
    target->DrawEllipse(D2D1::Ellipse(point(380, 180), 40 * unit, 20 * unit), &paint, 4 * unit);
    target->PushAxisAlignedClip(rect(20, 220, 160, 300), D2D1_ANTIALIAS_MODE_ALIASED);
    paint.SetColor(rgb(0xff8000)); target->FillRectangle(rect(0, 200, 200, 320), &paint);
    target->PushAxisAlignedClip(rect(60, 240, 120, 280), D2D1_ANTIALIAS_MODE_ALIASED);
    paint.SetColor(rgb(0x00ffff)); target->FillRectangle(rect(0, 200, 200, 320), &paint);
    target->PopAxisAlignedClip();
    paint.SetColor(rgb(0xff0000)); target->FillRectangle(rect(140, 260, 180, 280), &paint);
    target->PopAxisAlignedClip();
    paint.SetColor(rgb(0x0000ff)); target->FillRectangle(rect(180, 250, 190, 260), &paint);
    paint.SetColor(D2D1::ColorF(0xff0000, 0.5f)); target->FillRectangle(rect(220, 220, 300, 280), &paint);
    paint.SetColor(rgb(0xffffff));
    if (uiVerificationMode == 2) {
        for (unsigned i = 0; i < 2300; i++) {
            wchar_t text[16]; swprintf(text, 16, L"%04u", i);
            target->DrawText(text, (UINT32)wcslen(text), chromeFont, rect(20, 340, 60, 374), &paint, D2D1_DRAW_TEXT_OPTIONS_CLIP);
        }
        paint.SetColor(rgb(0x101010)); target->FillRectangle(rect(20, 330, 1060, 380), &paint);
        paint.SetColor(rgb(0xffffff));
    }
    wchar_t text[192];
    for (auto& ch : text) ch = L'M';
    target->DrawText(text, 192, chromeFont, rect(20, 340, 1060, 380), &paint, D2D1_DRAW_TEXT_OPTIONS_CLIP);
}

static void renderScene(double timeMs) {
    const bool animate = vex_window_animations_enabled() && GetForegroundWindow() == window && IsWindowEnabled(window);
    topChromeAnimationPending = false;
    const float edge = sidebarSlide.update(tabs.sidebar_width, timeMs, animate && animateSidebarSlide);
    animateSidebarSlide = sidebarSlide.pending(timeMs);
    topChromeAnimationPending |= animateSidebarSlide;
    VexTabStripLayout movingSidebar = tabs.sidebar_width > 0 ? tabs : sidebarTransitionLayout;
    movingSidebar.count = tabs.count;
    movingSidebar.selected = tabs.selected;
    movingSidebar.first_row.x += edge - movingSidebar.sidebar_width;
    const bool sliding = animateSidebarSlide && clientHeight > 44;
    beginWindowChromeFrame({ target, textFactory, chromeFont, chromeBoldFont, badgeFont, paneTitleFont, notificationFont, chromePalette, uiMetrics, &tabs,
        sliding ? &movingSidebar : nullptr, fmaxf(0.001f, edge), clientWidth, clientHeight, hoveredTabIndex, hoveredTabClose,
        timeMs, animate,
        chromePointerX, chromePointerY, !tooltipSuppressed && trackingMouseLeave && pointerCaptureState == PointerCaptureState::none && GetForegroundWindow() == window && IsWindowEnabled(window) });
    beginTerminalDrawingFrame({ &renderer, drawingFactory, textFactory, { terminalFonts[0], terminalFonts[1], terminalFonts[2], terminalFonts[3] }, &terminalLigatures, dpiScale, cellWidth, cellHeight, chromePalette.pane_bg });
    const bool compact = uiMetrics.pane_gap == 0;
    if (tabs.sidebar_width > 0) {
        const float sidebarBottom = sliding ? 44.0f : clientHeight;
        if (sidebarBottom > 44.0f || !compact) {
            const auto sidebar = D2D1::RectF(0, compact ? 44.0f : 0.0f, tabs.sidebar_width, sidebarBottom);
            brush->SetColor(rgb(chromePalette.pane_bg));
            target->FillRectangle(sidebar, brush);
            if (!compact) {
                brush->SetColor(rgb(0x000000, chromePalette.is_dark ? 0.10f : 0.03f));
                target->FillRectangle(sidebar, brush);
            }
            brush->SetColor(rgb(chromePalette.border, compact ? 0.42f : (chromePalette.is_dark ? 0.5f : 0.6f)));
            target->FillRectangle(D2D1::RectF(tabs.sidebar_width - 1, compact ? 44.0f : 7.0f, tabs.sidebar_width, sidebarBottom), brush);
        }
    }
    if (compact) {
        brush->SetColor(rgb(chromePalette.border, 0.42f));
        target->FillRectangle(D2D1::RectF(0, 43.0f, clientWidth, 44.0f), brush);
    }
    if (tabs.count) drawNewTabButton(timeMs, animate);
    drawWorkspaceCaptionControls(timeMs, animate);
    callbacks.paint(callbacks.context);
    if (tabs.count) offerWindowChromeShortcut(canAddTab() ? L"Ctrl + Shift + T" : L"Tab limit reached", plusButton());
    drawCaptionButtons(timeMs, animate);
    drawTerminalDialogBackdrop(*target, *brush, dpiScale);
    const float noticeInset = drawWindowsUpdate(*target, *brush, textFactory, chromeFont, chromePalette, timeMs);
    drawTerminalNotification(*target, *brush, textFactory, chromeBoldFont, notificationFont, chromePalette, noticeInset, timeMs);
    drawWindowChromeTooltip();
    // Windows 10 does not support DWMWA_BORDER_COLOR; draw a crisp 1px client-edge frame when restored.
    if (!dwmBorderSupported && !IsZoomed(window) && clientWidth > 2.0f && clientHeight > 2.0f) {
        brush->SetColor(rgb(chromePalette.is_dark ? chromePalette.border : chromePalette.active_tab_border, chromePalette.is_dark ? 0.78f : 0.65f));
        target->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(0.5f, 0.5f, clientWidth - 0.5f, clientHeight - 0.5f), 0.0f, 0.0f), brush, 1.0f);
    }
    const double deadline = windowChromeTooltipDeadline();
    if (deadline != tooltipDeadline) {
        if (tooltipDeadline) KillTimer(window, tooltipTimer);
        tooltipDeadline = deadline;
        if (deadline && !SetTimer(window, tooltipTimer, (UINT)fmax(1.0, ceil(deadline - timeMs)), nullptr)) hideChromeTooltip();
    }
    if (uiVerificationMode) renderUiVerificationScene();
}

static constexpr UINT rendererReadyMessage = WM_APP + 14;

// Creating the GPU device takes hundreds of milliseconds; show a themed surface meanwhile so the
// window appears immediately instead of the first paint blocking on the device worker.
static void paintStartupPlaceholder() {
    if (HDC dc = GetDC(window)) {
        RECT bounds;
        if (GetClientRect(window, &bounds)) {
            const uint32_t rgb = chromePalette.titlebar_bg;
            HBRUSH brush = CreateSolidBrush(RGB((rgb >> 16) & 255, (rgb >> 8) & 255, rgb & 255));
            FillRect(dc, &bounds, brush);
            DeleteObject(brush);
        }
        ReleaseDC(window, dc);
    }
    if (startupCloaked) {
        DwmFlush();
        const BOOL cloak = FALSE;
        DwmSetWindowAttribute(window, DWMWA_CLOAK, &cloak, sizeof(cloak));
        startupCloaked = false;
        startupMilestone("placeholder shown");
    }
}

static bool drawWindow(void* pixels = nullptr, UINT stride = 0) {
    RECT bounds;
    if (!IsWindow(window) || !refreshRenderVisibility() || !GetClientRect(window, &bounds) || bounds.right <= 0 || bounds.bottom <= 0) return false;
    // Self-tests capture deterministic frames and must keep the synchronous first paint.
    if (!renderer.ready() && !firstFrame && !pixels && !selftestEnabled() && !renderer.devicePreparationFinished()) {
        paintStartupPlaceholder();
        return false;
    }
    HRESULT result = createRenderTarget();
    if (SUCCEEDED(result)) {
        const bool nativeMica = dwmBackdropSupported && renderer.composition() && !pixels;
        const uint32_t background = uiMetrics.pane_gap == 0 ? chromePalette.pane_bg : chromePalette.titlebar_bg;
        const uint8_t opacity = nativeMica ? (chromePalette.is_dark ? 46 : 61) : 255;
        result = renderer.beginFrame(background, opacity);
    }
    if (FAILED(result)) { rendererFault(result); return false; }
    if (frameSchedule == FrameSchedule::posted || frameSchedule == FrameSchedule::output) {
        if (outputFrameTimer) CancelWaitableTimer(outputFrameTimer);
        frameSchedule = FrameSchedule::none;
    }
    paintCount++;
    LARGE_INTEGER sceneBegin; QueryPerformanceCounter(&sceneBegin);
    if (measureFrameTiming) {
        if (frameRequestCounter.QuadPart) {
            frameRequestDelayUs = (UINT64)((sceneBegin.QuadPart - frameRequestCounter.QuadPart) * 1000000 / counterFrequency.QuadPart);
            frameRequestCounter.QuadPart = 0;
        }
    }
    workspaceAnimationPending = false;
    renderScene(1000.0 * sceneBegin.QuadPart / counterFrequency.QuadPart);
    if (measureFrameTiming) {
        LARGE_INTEGER sceneEnd; QueryPerformanceCounter(&sceneEnd);
        sceneDurationUs = (UINT64)((sceneEnd.QuadPart - sceneBegin.QuadPart) * 1000000 / counterFrequency.QuadPart);
    }
    result = renderer.endFrame(pixels, stride);
    if (FAILED(result)) { rendererFault(result); return false; }
    rendererRecoveryAttempts = 0;
    // Preparation and a blocking Present already consume the interval; do not add another full period afterward.
    nextOutputFrame = sceneBegin.QuadPart + outputFrameTicks;
    if ((workspaceAnimationPending || topChromeAnimationPending || windowChromeAnimationPending() || windowChromeEffectsPending() || terminalNotificationAnimationPending() || windowsUpdateAnimationPending()) &&
        frameSchedule != FrameSchedule::synchronized) invalidateOutputFrame();
    if (SUCCEEDED(result) && !firstFrame) {
        firstFrame = true;
        startupMilestone("first frame");
        if (startupCloaked) {
            // Let DWM consume the prepared surface before exposing the non-client frame.
            DwmFlush();
            const BOOL cloak = FALSE;
            DwmSetWindowAttribute(window, DWMWA_CLOAK, &cloak, sizeof(cloak));
            startupCloaked = false;
        }
        // Still discovered promptly, but only once the window is visible.
        checkWindowsUpdatesAutomatically();
        vex_window_schedule_copy_check(20);
    }
    return SUCCEEDED(result);
}

static void updateCaptureScale() {
    const float dpi = (float)GetDpiForWindow(window);
    dpiScale = dpi > 0.0f ? (dpi / 96.0f) : 1.0f;
}
static void drawToDc(HDC dc) {
    if (!drawingFactory || !window || !dc) return;
    updateCaptureScale();
    drawCapturedWindow(window, dc, drawWindow);
}
static bool saveCaptureBmp() {
    if (!drawingFactory || !window) return false;
    updateCaptureScale();
    return saveWindowCaptureBmp(window, drawWindow);
}

// Return an owned UTF-8 buffer. No application callback runs while the clipboard
// is locked: callbacks can write to it again or pump window messages.
static DWORD readClipboardText(uint8_t** output, size_t* length) {
    *output = nullptr;
    *length = 0;
    DWORD error = ERROR_SUCCESS;
    if (!OpenClipboard(window)) error = GetLastError() ? GetLastError() : ERROR_BUSY;
    else {
        if (IsClipboardFormatAvailable(CF_UNICODETEXT)) {
            HANDLE data = GetClipboardData(CF_UNICODETEXT);
            auto text = data ? static_cast<const wchar_t*>(GlobalLock(data)) : nullptr;
            if (!text) error = GetLastError() ? GetLastError() : ERROR_INVALID_DATA;
            else {
                SIZE_T capacity = GlobalSize(data) / sizeof(wchar_t);
                size_t units = 0;
                while (units < capacity && units < 1024 * 1024 && text[units]) units++;
                if (units >= capacity || units >= 1024 * 1024) error = ERROR_BUFFER_OVERFLOW;
                else if (units) {
                    int size = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text, (int)units, nullptr, 0, nullptr, nullptr);
                    if (size <= 0) error = GetLastError();
                    else if (size > 1024 * 1024) error = ERROR_BUFFER_OVERFLOW;
                    else {
                        auto bytes = static_cast<uint8_t*>(HeapAlloc(GetProcessHeap(), 0, size));
                        if (!bytes) error = ERROR_OUTOFMEMORY;
                        else {
                            if (WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text, (int)units, (char*)bytes, size, nullptr, nullptr)) {
                                *output = bytes;
                                *length = (size_t)size;
                            } else {
                                error = GetLastError();
                                HeapFree(GetProcessHeap(), 0, bytes);
                            }
                        }
                    }
                }
                GlobalUnlock(data);
            }
        }
        CloseClipboard();
    }
    return error;
}
static void pasteClipboard() {
    uint8_t* bytes;
    size_t length;
    const DWORD error = readClipboardText(&bytes, &length);
    if (bytes) {
        nextOutputFrame = 0;
        callbacks.paste(callbacks.context, bytes, length);
        HeapFree(GetProcessHeap(), 0, bytes);
    }
    if (error) {
        char message[160];
        snprintf(message, sizeof(message), "Vex native paste failed (Win32 %lu). Clipboard text must be valid Unicode and at most 1 MiB.", (unsigned long)error);
        constexpr uint8_t title[] = "Clipboard unavailable";
        vex_window_notice(VexNoticeRequest{VEX_NOTICE_ERROR, {title, sizeof(title) - 1},
            {reinterpret_cast<const uint8_t*>(message), strlen(message)}});
    }
}
extern "C" void vex_window_paste_clipboard() { pasteClipboard(); }
extern "C" void vex_window_schedule_copy_check(uint32_t delay_ms) {
    const ULONGLONG deadline = GetTickCount64() + delay_ms;
    if (copyCheckDeadline && copyCheckDeadline <= deadline) return;
    if (SetTimer(window, copyCheckTimer, delay_ms ? delay_ms : 1, nullptr)) copyCheckDeadline = deadline;
}
static void clipboardUpdated() {
    ++clipboardUpdates;
    KillTimer(window, clipboardRetryTimer);
    const DWORD sequence = GetClipboardSequenceNumber();
    if (sequence == clipboardSequence || GetForegroundWindow() != window) return;
    const HWND owner = GetClipboardOwner();
    DWORD pid = 0;
    if (owner) GetWindowThreadProcessId(owner, &pid);
    clipboardOwnerPid = pid;
    // Vex already handles its own selections and OSC writes synchronously.
    if (pid == GetCurrentProcessId()) { clipboardSequence = sequence; return; }
    const uint32_t token = pid ? vex_pty_clipboard_token(pid) : 0;
    clipboardToken = token;
    // WSL/remote clipboard relays can own the HWND outside the PTY's job.
    // Token 0 is untrusted: Zig requires tighter input correlation and unchanged
    // visible source text instead of identifying a relay by executable name.
    uint8_t* bytes;
    size_t length;
    const DWORD error = readClipboardText(&bytes, &length);
    clipboardReadError = error;
    if (error == ERROR_BUSY || error == ERROR_ACCESS_DENIED) {
        if (++clipboardRetries <= 5) SetTimer(window, clipboardRetryTimer, 20, nullptr);
        return;
    }
    clipboardSequence = sequence;
    clipboardRetries = 0;
    // Unattributed providers are accepted only if Zig can associate the text
    // with a recent operation in the active pane.
    if (!error && bytes && GetClipboardSequenceNumber() == sequence && callbacks.clipboard) {
        ++clipboardTextUpdates;
        callbacks.clipboard(callbacks.context, token, bytes, length);
    }
    if (bytes) HeapFree(GetProcessHeap(), 0, bytes);
}
static uint32_t currentModifiers() {
    return (GetKeyState(VK_SHIFT) < 0 ? 1u : 0u) | (GetKeyState(VK_CONTROL) < 0 ? 2u : 0u) | (GetKeyState(VK_MENU) < 0 ? 4u : 0u);
}
static bool isAltGrTextChord(uint32_t key, LPARAM lparam, uint32_t mods) {
    if ((mods & 6u) != 6u || !(GetKeyState(VK_RMENU) < 0)) return false;
    // AltGr on international layouts synthesizes Ctrl+Alt; let TranslateMessage emit localized glyphs.
    BYTE state[256];
    if (!GetKeyboardState(state)) return false;
    WCHAR out[8];
    UINT scan = (UINT)((lparam >> 16) & 0xff);
    int rc = ToUnicodeEx((UINT)key, scan, state, out, 8, 0x4, GetKeyboardLayout(0));
    return rc < 0 || (rc > 0 && out[0] >= 0x20);
}
static bool handleKey(uint32_t key, uint32_t action, LPARAM lparam) {
    uint32_t mods = currentModifiers();
    if (action != 0 && ((key == 'V' && mods == 3) || (key == VK_INSERT && mods == 1))) { pasteClipboard(); return true; }
    if (action != 0 && isAltGrTextChord(key, lparam, mods)) return false;
    UINT mapped = MapVirtualKeyW((UINT)key, MAPVK_VK_TO_CHAR);
    uint32_t codepoint = (mapped & 0x80000000u) ? 0u : (uint32_t)(mapped & 0xffffu);
    return callbacks.key(callbacks.context, key, mods, action, codepoint);
}
static void updateTopChromeHover(float x, float y);
static void setPointerCursor(uint32_t response) {
    const bool chromeButton = hoveredCaptionButton != 0 || hoveredNewTab || hoveredShellPicker || hoveredSidebarToggle ||
        hoveredOverview || hoveredCaptionSplit >= 0 || hoveredTabIndex != -1;
    uint16_t resource = response == VEX_POINTER_RIGHT ? 32644 : response == VEX_POINTER_DOWN ? 32645 :
        response == VEX_POINTER_LINK || chromeButton ? 32649 :
        response == VEX_POINTER_SELECTION || response == VEX_POINTER_TEXT ? 32513 : 32512;
    SetCursor(LoadCursorW(nullptr, MAKEINTRESOURCEW(resource)));
}
static void refreshHoverCursor(HWND hwnd) {
    if (!IsWindowEnabled(hwnd) || pointerCaptureState != PointerCaptureState::none || pressedWorkspaceButton != WorkspaceButton::none) return;
    POINT point;
    if (!GetCursorPos(&point) || WindowFromPoint(point) != hwnd || !ScreenToClient(hwnd, &point)) return;
    RECT bounds;
    if (!GetClientRect(hwnd, &bounds) || point.x < 0 || point.y < 0 || point.x >= bounds.right || point.y >= bounds.bottom) return;
    const float scale = GetDpiForWindow(hwnd) / 96.0f;
    const float x = point.x / scale, y = point.y / scale;
    updateChromeTooltipPointer(x, y);
    updateTopChromeHover(x, y);
    const auto notice = notificationPointer(x, y, false);
    if (notice != NotificationHit::none) { setNotificationCursor(notice); return; }
    setPointerCursor(callbacks.pointer(callbacks.context, VEX_POINTER_HOVER, x, y, currentModifiers()));
}
extern "C" void vex_window_refresh_hover_cursor() { if (window) refreshHoverCursor(window); }
extern "C" int vex_window_cancel_pointer_capture() {
    if (pointerCaptureState == PointerCaptureState::none || pointerCaptureState == PointerCaptureState::cancelled) return 0;
    bool captured = pointerCaptureState == PointerCaptureState::dragging;
    // Suppress a later button-up over chrome even after capture has been stolen or deliberately released.
    pointerCaptureState = PointerCaptureState::cancelled;
    if (captured && GetCapture() == window && !ReleaseCapture()) {
        DWORD error = GetLastError();
        return (int)(error ? error : ERROR_INVALID_HANDLE);
    }
    return 0;
}
extern "C" bool vex_window_has_pointer_capture() {
    return window && GetCapture() == window;
}
static void releasePointerCapture() {
    int error = vex_window_cancel_pointer_capture();
    if (error) { platformError = error; DestroyWindow(window); }
}
static void cancelPointerGesture() {
    if (pointerCaptureState == PointerCaptureState::none || pointerCaptureState == PointerCaptureState::cancelled) return;
    callbacks.pointer(callbacks.context, VEX_POINTER_CANCEL, 0, 0, currentModifiers());
    // Also release if a failed application ignores further callbacks during destruction.
    releasePointerCapture();
}
static void capturePointerGesture(HWND hwnd) {
    pointerCaptureState = PointerCaptureState::dragging;
    SetCapture(hwnd);
    if (GetCapture() != hwnd) cancelPointerGesture();
}
static void beginPointerGesture(HWND hwnd, float x, float y) {
    uint32_t response = callbacks.pointer(callbacks.context, VEX_POINTER_BEGIN, x, y, currentModifiers());
    if (response == VEX_POINTER_NORMAL) return;
    SetFocus(hwnd);
    if (response == VEX_POINTER_TAB_ARMED) pointerCaptureState = PointerCaptureState::armed;
    else capturePointerGesture(hwnd);
    setPointerCursor(response);
}
static int hitCaptionButton(float x, float y) {
    if (y < 0.0f || y >= 44.0f || x < clientWidth - 120.0f || x >= clientWidth) return 0;
    return x >= clientWidth - 40.0f ? 3 : x >= clientWidth - 80.0f ? 2 : 1;
}
static void clearCaptionPress(HWND hwnd) {
    if (!pressedCaptionButton) return;
    pressedCaptionButton = 0;
    if (GetCapture() == hwnd) ReleaseCapture();
    vex_window_invalidate();
}
static void beginCaptionPress(HWND hwnd, int button) {
    hideChromeTooltip();
    pressedCaptionButton = button;
    SetCapture(hwnd);
    if (GetCapture() != hwnd) clearCaptionPress(hwnd);
    vex_window_invalidate();
}
static void updateTopChromeHover(float x, float y) {
    int nextCaption = 0;
    int nextSplit = -1;
    bool nextNewTab = false, nextShellPicker = false, nextToggle = false, nextOverview = false;
    ChromeTabHit hit;
    if (pointerCaptureState == PointerCaptureState::none) {
        nextCaption = hitCaptionButton(x, y);
        if (!nextCaption && tabs.count) {
            const auto button = hitWorkspaceButton(x, y);
            nextNewTab = button == WorkspaceButton::plus;
            nextShellPicker = button == WorkspaceButton::shellPicker;
            nextToggle = button == WorkspaceButton::sidebar;
            nextOverview = chromeContains(overviewButton(), x, y);
            nextSplit = hitCaptionSplit(x, y);
            hit = hitChromeTab(x, y);
        }
    }
    if (nextCaption != hoveredCaptionButton ||
        nextNewTab != hoveredNewTab || nextShellPicker != hoveredShellPicker ||
        nextToggle != hoveredSidebarToggle || nextOverview != hoveredOverview || nextSplit != hoveredCaptionSplit ||
        hit.index != hoveredTabIndex || hit.close != hoveredTabClose) {
        hoveredCaptionButton = nextCaption;
        hoveredNewTab = nextNewTab;
        hoveredShellPicker = nextShellPicker;
        hoveredSidebarToggle = nextToggle;
        hoveredOverview = nextOverview;
        hoveredCaptionSplit = nextSplit;
        hoveredTabIndex = hit.index;
        hoveredTabClose = hit.close;
        vex_window_invalidate();
    }
}
static LRESULT CALLBACK windowProcedure(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam) {
    switch (message) {
    case WM_NCCALCSIZE: {
        if (wparam && IsZoomed(hwnd)) {
            auto params = reinterpret_cast<NCCALCSIZE_PARAMS*>(lparam);
            UINT dpi = GetDpiForWindow(hwnd);
            int frame = GetSystemMetricsForDpi(SM_CXSIZEFRAME, dpi) + GetSystemMetricsForDpi(SM_CXPADDEDBORDER, dpi);
            params->rgrc[0].left += frame;
            params->rgrc[0].top += frame;
            params->rgrc[0].right -= frame;
            params->rgrc[0].bottom -= frame;
        }
        return 0;
    }
    case WM_NCACTIVATE:
        return DefWindowProcW(hwnd, message, wparam, -1);
    case WM_NCRBUTTONUP:
        if (wparam == HTCAPTION && !selftestEnabled()) {
            showWindowSystemMenu(hwnd, GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam));
            return 0;
        }
        break;
    case WM_NCMOUSEMOVE:
        if (wparam == HTMAXBUTTON) {
            TRACKMOUSEEVENT tracking = { sizeof(tracking), TME_LEAVE | TME_NONCLIENT, hwnd, 0 };
            TrackMouseEvent(&tracking);
            POINT point = { GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam) };
            ScreenToClient(hwnd, &point);
            const float scale = GetDpiForWindow(hwnd) / 96.0f;
            updateTopChromeHover(point.x / scale, point.y / scale);
            hideChromeTooltip();
        } else if (hoveredCaptionButton == 2) {
            updateTopChromeHover(-1, -1);
        }
        break;
    case WM_NCMOUSELEAVE:
        if (hoveredCaptionButton == 2) updateTopChromeHover(-1, -1);
        break;
    case WM_NCLBUTTONDOWN: case WM_NCLBUTTONDBLCLK:
        if (wparam == HTMAXBUTTON) {
            beginCaptionPress(hwnd, 2);
            return 0;
        }
        break;
    case WM_NCHITTEST: {
        POINT point = {GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)};
        ScreenToClient(hwnd, &point);
        RECT bounds; GetClientRect(hwnd, &bounds);
        if (point.x < 0 || point.y < 0 || point.x >= bounds.right || point.y >= bounds.bottom) {
            return DefWindowProcW(hwnd, message, wparam, lparam);
        }
        int edge = (int)(6 * GetDpiForWindow(hwnd) / 96.0f);
        if (!IsZoomed(hwnd)) {
            bool left = point.x < edge, right = point.x >= bounds.right - edge;
            bool top = point.y < edge, bottom = point.y >= bounds.bottom - edge;
            if (top && left) return HTTOPLEFT;
            if (top && right) return HTTOPRIGHT;
            if (bottom && left) return HTBOTTOMLEFT;
            if (bottom && right) return HTBOTTOMRIGHT;
            if (left) return HTLEFT;
            if (right) return HTRIGHT;
            if (top) return HTTOP;
            if (bottom) return HTBOTTOM;
        }
        float scale = GetDpiForWindow(hwnd) / 96.0f;
        const float x = point.x / scale, y = point.y / scale;
        // Let the shell identify the custom maximize button for Windows 11 Snap Layouts.
        if (hitCaptionButton(x, y) == 2) return HTMAXBUTTON;
        if (y < 44 && x < clientWidth - 120 &&
            (!tabs.count || (!chromeContains(tabs.toggle, x, y) && !chromeContains(plusButton(), x, y) &&
             !chromeContains(shellPickerButton(), x, y) && !chromeContains(overviewButton(), x, y) &&
             hitCaptionSplit(x, y) < 0 && hitChromeTab(x, y).index < 0))) return HTCAPTION;
        return HTCLIENT;
    }
    case WM_GETMINMAXINFO: {
        auto limits = reinterpret_cast<MINMAXINFO*>(lparam);
        float scale = GetDpiForWindow(hwnd) / 96.0f;
        limits->ptMinTrackSize = POINT{(LONG)(640 * scale), (LONG)(400 * scale)};
        MONITORINFO monitor = {}; monitor.cbSize = sizeof(monitor);
        if (GetMonitorInfoW(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), &monitor)) {
            limits->ptMaxPosition = POINT{monitor.rcWork.left - monitor.rcMonitor.left, monitor.rcWork.top - monitor.rcMonitor.top};
            limits->ptMaxSize = POINT{monitor.rcWork.right - monitor.rcWork.left, monitor.rcWork.bottom - monitor.rcWork.top};
        }
        return 0;
    }
    case WM_SETCURSOR:
        if (LOWORD(lparam) == HTCLIENT) {
            POINT point;
            if (!GetCursorPos(&point) || !ScreenToClient(hwnd, &point)) break;
            float scale = GetDpiForWindow(hwnd) / 96.0f;
            float x = point.x / scale, y = point.y / scale;
            updateTopChromeHover(x, y);
            const auto notice = notificationPointer(x, y, false);
            if (notice != NotificationHit::none) { setNotificationCursor(notice); return TRUE; }
            setPointerCursor(callbacks.pointer(callbacks.context, VEX_POINTER_HOVER, x, y, currentModifiers()));
            return TRUE;
        }
        break;
    case WM_LBUTTONDBLCLK: {
        if (overviewLeftPress) {
            overviewLeftPress = false;
            return 0;
        }
        float scale = GetDpiForWindow(hwnd) / 96.0f;
        float x = GET_X_LPARAM(lparam) / scale, y = GET_Y_LPARAM(lparam) / scale;
        const auto hit = hitChromeTab(x, y);
        if (hit.index >= 0 && !hit.close) {
            cancelPointerGesture();
            pointerCaptureState = PointerCaptureState::none;
            callbacks.action(callbacks.context, 8, (uint32_t)hit.index);
            return 0;
        }
        [[fallthrough]];
    }
    case WM_LBUTTONDOWN: case WM_MBUTTONDOWN: {
        hideChromeTooltip();
        cancelPointerGesture();
        clearWorkspacePress(hwnd);
        pointerCaptureState = PointerCaptureState::none;
        float scale = GetDpiForWindow(hwnd) / 96.0f;
        float x = GET_X_LPARAM(lparam) / scale, y = GET_Y_LPARAM(lparam) / scale;
        if (message != WM_MBUTTONDOWN) overviewLeftPress = false;
        const uint32_t noticeButton = message == WM_MBUTTONDOWN ? 4u : 1u;
        notificationMouseButtons &= ~noticeButton;
        const auto notice = notificationPointer(x, y, message == WM_LBUTTONDOWN);
        if (notice != NotificationHit::none) {
            notificationMouseButtons |= noticeButton;
            setNotificationCursor(message == WM_LBUTTONDOWN && notice == NotificationHit::close ? NotificationHit::body : notice);
            return 0;
        }
        if (const int caption = message == WM_MBUTTONDOWN ? 0 : hitCaptionButton(x, y)) {
            beginCaptionPress(hwnd, caption);
            return 0;
        }
        if (overviewOwnsPoint(y)) {
            if (message != WM_MBUTTONDOWN) {
                overviewLeftPress = true;
                callbacks.pointer(callbacks.context, VEX_POINTER_BEGIN, x, y, currentModifiers());
            }
            return 0;
        }
        const auto hit = hitChromeTab(x, y);
        const int split = message != WM_MBUTTONDOWN ? hitCaptionSplit(x, y) : -1;
        const auto button = message != WM_MBUTTONDOWN ? hitWorkspaceButton(x, y) : WorkspaceButton::none;
        if (hit.index >= 0) {
            if (hit.close || message == WM_MBUTTONDOWN) callbacks.action(callbacks.context, 16, (uint32_t)hit.index);
            else beginPointerGesture(hwnd, x, y);
        } else if (button != WorkspaceButton::none) {
            pressedWorkspaceButton = button;
            SetCapture(hwnd);
            if (GetCapture() != hwnd) clearWorkspacePress(hwnd);
            updateTopChromeHover(x, y);
            vex_window_invalidate();
        } else if (message != WM_MBUTTONDOWN && tabs.count && chromeContains(overviewButton(), x, y)) callbacks.action(callbacks.context, 11, 0);
        else if (split >= 0) callbacks.action(callbacks.context, split == 0 ? 1u : 2u, 0);
        else if (y >= 44) {
            if (message != WM_MBUTTONDOWN) {
                beginPointerGesture(hwnd, x, y);
                if (pointerCaptureState == PointerCaptureState::none) callbacks.click(callbacks.context, x, y);
            } else {
                SetFocus(hwnd);
                callbacks.mouse_button(callbacks.context, 3, true, x, y, currentModifiers());
            }
        }
        return 0;
    }
    case WM_MBUTTONUP: {
        if (notificationMouseButtons & 4u) { notificationMouseButtons &= ~4u; return 0; }
        float scale = GetDpiForWindow(hwnd) / 96.0f;
        float x = GET_X_LPARAM(lparam) / scale, y = GET_Y_LPARAM(lparam) / scale;
        callbacks.mouse_button(callbacks.context, 3, false, x, y, currentModifiers());
        return 0;
    }
    case WM_RBUTTONDOWN: {
        hideChromeTooltip();
        float scale = GetDpiForWindow(hwnd) / 96.0f;
        float x = GET_X_LPARAM(lparam) / scale, y = GET_Y_LPARAM(lparam) / scale;
        notificationMouseButtons &= ~2u;
        if (notificationPointer(x, y, false) != NotificationHit::none) { notificationMouseButtons |= 2u; return 0; }
        if (y >= 44) {
            SetFocus(hwnd);
            callbacks.mouse_button(callbacks.context, 2, true, x, y, currentModifiers());
        }
        return 0;
    }
    case WM_RBUTTONUP: {
        if (notificationMouseButtons & 2u) { notificationMouseButtons &= ~2u; return 0; }
        float scale = GetDpiForWindow(hwnd) / 96.0f;
        float x = GET_X_LPARAM(lparam) / scale, y = GET_Y_LPARAM(lparam) / scale;
        callbacks.mouse_button(callbacks.context, 2, false, x, y, currentModifiers());
        return 0;
    }
    case WM_LBUTTONUP: {
        if (notificationMouseButtons & 1u) { notificationMouseButtons &= ~1u; return 0; }
        float scale = GetDpiForWindow(hwnd) / 96.0f;
        float x = GET_X_LPARAM(lparam) / scale, y = GET_Y_LPARAM(lparam) / scale;
        if (pressedWorkspaceButton != WorkspaceButton::none) {
            const auto pressed = pressedWorkspaceButton;
            const bool activate = hitWorkspaceButton(x, y) == pressed;
            clearWorkspacePress(hwnd);
            if (activate) {
                pointerSidebarToggle = pressed == WorkspaceButton::sidebar;
                callbacks.action(callbacks.context, pressed == WorkspaceButton::sidebar ? 28u : pressed == WorkspaceButton::plus ? 0u : 18u, 0);
                pointerSidebarToggle = false;
                updateTopChromeHover(x, y);
            }
            return 0;
        }
        if (const int caption = pressedCaptionButton) {
            const bool activate = hitCaptionButton(x, y) == caption;
            clearCaptionPress(hwnd);
            updateTopChromeHover(x, y);
            if (activate) {
                const WPARAM command = caption == 3 ? SC_CLOSE : caption == 1 ? SC_MINIMIZE : IsZoomed(hwnd) ? SC_RESTORE : SC_MAXIMIZE;
                SendMessageW(hwnd, WM_SYSCOMMAND, command, 0);
            }
            return 0;
        }
        if (pointerCaptureState != PointerCaptureState::none) {
            if (pointerCaptureState == PointerCaptureState::armed || pointerCaptureState == PointerCaptureState::dragging) callbacks.pointer(callbacks.context, VEX_POINTER_END, x, y, currentModifiers());
            releasePointerCapture();
            pointerCaptureState = PointerCaptureState::none;
            return 0;
        }
        return 0;
    }
    case WM_MOUSEMOVE: {
        if (!trackingMouseLeave) {
            TRACKMOUSEEVENT tme = {};
            tme.cbSize = sizeof(tme);
            tme.dwFlags = TME_LEAVE;
            tme.hwndTrack = hwnd;
            if (TrackMouseEvent(&tme)) trackingMouseLeave = true;
        }
        float scale = GetDpiForWindow(hwnd) / 96.0f;
        float x = GET_X_LPARAM(lparam) / scale, y = GET_Y_LPARAM(lparam) / scale;
        updateChromeTooltipPointer(x, y);
        if (pressedCaptionButton) {
            if (!(wparam & MK_LBUTTON)) clearCaptionPress(hwnd);
            updateTopChromeHover(x, y);
            setPointerCursor(VEX_POINTER_NORMAL);
            return 0;
        }
        if (pressedWorkspaceButton != WorkspaceButton::none) {
            if (!(wparam & MK_LBUTTON)) clearWorkspacePress(hwnd);
            updateTopChromeHover(x, y);
            setPointerCursor(VEX_POINTER_NORMAL);
            return 0;
        }
        if (pointerCaptureState == PointerCaptureState::cancelled && !(wparam & MK_LBUTTON)) pointerCaptureState = PointerCaptureState::none;
        if (pointerCaptureState == PointerCaptureState::none) {
            const auto notice = notificationPointer(x, y, false);
            if (notice != NotificationHit::none) { hideChromeTooltip(); setNotificationCursor(notice); return 0; }
        } else notificationPointer(-1, -1, false);
        if (pointerCaptureState == PointerCaptureState::armed && !(wparam & MK_LBUTTON)) cancelPointerGesture();
        uint32_t event = pointerCaptureState == PointerCaptureState::armed || pointerCaptureState == PointerCaptureState::dragging ? VEX_POINTER_MOVE : VEX_POINTER_HOVER;
        uint32_t response = callbacks.pointer(callbacks.context, event, x, y, currentModifiers());
        if (pointerCaptureState == PointerCaptureState::armed && response == VEX_POINTER_TAB_DRAGGING) capturePointerGesture(hwnd);
        else if (response == VEX_POINTER_NORMAL || response == VEX_POINTER_LINK || response == VEX_POINTER_TEXT) cancelPointerGesture();
        updateTopChromeHover(x, y);
        setPointerCursor(response);
        return 0;
    }
    case WM_MOUSELEAVE:
        hideChromeTooltip();
        chromePointerX = chromePointerY = -1;
        notificationPointer(-1, -1, false);
        trackingMouseLeave = false;
        if (pointerCaptureState == PointerCaptureState::armed && !(GetKeyState(VK_LBUTTON) < 0)) cancelPointerGesture();
        if (hoveredCaptionButton != 0 || hoveredNewTab || hoveredShellPicker ||
            hoveredSidebarToggle || hoveredOverview || hoveredCaptionSplit >= 0 || hoveredTabIndex != -1 || hoveredTabClose) {
            hoveredCaptionButton = 0;
            hoveredNewTab = false;
            hoveredShellPicker = false;
            hoveredSidebarToggle = hoveredOverview = false;
            hoveredCaptionSplit = -1;
            hoveredTabIndex = -1;
            hoveredTabClose = false;
            vex_window_invalidate();
        }
        return 0;
    case WM_CAPTURECHANGED: case WM_CANCELMODE:
        clearCaptionPress(hwnd);
        clearWorkspacePress(hwnd);
        cancelPointerGesture();
        return 0;
    case WM_DISPLAYCHANGE:
        outputMonitor = nullptr;
        if (window) updateOutputCadence();
        break;
    case WM_WINDOWPOSCHANGED:
        if (window) updateOutputCadence();
        repositionTerminalDialogs();
        break;
    case WM_SIZE:
        clearWorkspacePress(hwnd);
        if (window) refreshRenderVisibility(true);
        callbacks.cursor_activity(callbacks.context, !renderingSuspended && wparam != SIZE_MINIMIZED && IsWindowVisible(hwnd) && GetFocus() == hwnd);
        if (wparam != SIZE_MINIMIZED && window) {
            RECT bounds;
            if (!GetClientRect(hwnd, &bounds) || bounds.right <= 0 || bounds.bottom <= 0) return 0;
            if (renderer.ready()) {
                HRESULT result = resizeRenderer((UINT)bounds.right, (UINT)bounds.bottom, (float)GetDpiForWindow(hwnd));
                if (FAILED(result)) {
                    rendererFault(result);
                    if (!IsWindow(hwnd)) return 0;
                }
            }
            updateWindowMetrics(); InvalidateRect(hwnd, nullptr, FALSE);
        }
        return 0;
    case WM_DPICHANGED: {
        clearWorkspacePress(hwnd);
        cancelPointerGesture();
        renderer.ui.batches.clearGlyphCache();
        auto bounds = reinterpret_cast<RECT*>(lparam);
        if (!SetWindowPos(hwnd, nullptr, bounds->left, bounds->top, bounds->right - bounds->left, bounds->bottom - bounds->top, SWP_NOZORDER | SWP_NOACTIVATE)) {
            DWORD error = GetLastError();
            platformError = (int)(error ? error : ERROR_INVALID_WINDOW_HANDLE);
            DestroyWindow(hwnd);
            return 0;
        }
        // A DPI transition need not change physical bounds, so WM_SIZE alone cannot refresh DIP geometry.
        if (renderer.ready() && !IsIconic(hwnd)) {
            RECT client;
            if (!GetClientRect(hwnd, &client)) { rendererFault(HRESULT_FROM_WIN32(GetLastError())); return 0; }
            if (client.right > 0 && client.bottom > 0) {
                HRESULT result = resizeRenderer((UINT)client.right, (UINT)client.bottom, (float)HIWORD(wparam));
                if (FAILED(result)) {
                    rendererFault(result);
                    if (!IsWindow(hwnd)) return 0;
                }
            }
        }
        updateWindowMetrics(); repositionTerminalDialogs(); InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    }
    case WM_ERASEBKGND:
        if (dwmBackdropSupported && renderer.composition() && wparam) {
            RECT rc;
            if (GetClientRect(hwnd, &rc)) FillRect(reinterpret_cast<HDC>(wparam), &rc, static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH)));
        }
        return 1;
    case WM_PAINT: { PAINTSTRUCT paint; BeginPaint(hwnd, &paint); drawWindow(); EndPaint(hwnd, &paint); return 0; }
    case WM_PRINT:
    case WM_PRINTCLIENT:
        drawToDc((HDC)wparam);
        return 0;
    case WM_APP + 1: {
        const bool fromPump = dispatchingPtyOutput;
        dispatchingPtyOutput = false; // Nested dispatch does not own a turn in the main pump.
        if (wparam > UINT32_MAX) return 0;
        uint32_t token = (uint32_t)wparam;
        const uint8_t* bytes; size_t length;
        if (vex_pty_borrow_output(token, &bytes, &length)) {
            if (!firstOutput) { firstOutput = true; startupMilestone("first PTY output"); }
            bool visible = callbacks.output(callbacks.context, token, bytes, length);
            // Posted PTY messages outrank hardware input. Keep parsing the queued blocks in order,
            // but briefly stop their readers from refilling the queue when input is waiting.
            const bool defer = fromPump && (ptyAcksDeferred || (HIWORD(GetQueueStatus(QS_INPUT)) & QS_INPUT));
            vex_pty_ack_output(token, defer);
            ptyAcksDeferred |= defer;
            // Deadline check also renders when posted pipe events starve WM_TIMER.
            if (visible) invalidateOutputFrame();
            else if (frameSchedule != FrameSchedule::none && GetTickCount64() >= frameDeadline) renderScheduledFrame();
        }
        return 0;
    }
    case WM_APP + 2: return selftestEnabled() && wparam <= UINT32_MAX ? (LRESULT)callbacks.probe(callbacks.context, (uint32_t)wparam) : 0;
    case WM_APP + 3:
        if (wparam <= UINT32_MAX && vex_pty_exists((uint32_t)wparam))
            callbacks.session_error(callbacks.context, (uint32_t)wparam, lparam ? (uint32_t)lparam : ERROR_WRITE_FAULT);
        return 0;
    case WM_APP + 13:
        if (wparam <= UINT32_MAX && vex_pty_exists((uint32_t)wparam) && callbacks.process_changed)
            callbacks.process_changed(callbacks.context, (uint32_t)wparam);
        return 0;
    case WM_APP + 4:
        if (wparam <= UINT32_MAX && vex_pty_exists((uint32_t)wparam)) callbacks.exited(callbacks.context, (uint32_t)wparam, (uint32_t)lparam);
        return 0;
    case WM_APP + 5:
        if (selftestEnabled() && wparam <= 19 && lparam >= 0 && (uint64_t)lparam <= UINT32_MAX) callbacks.action(callbacks.context, (uint32_t)wparam, (uint32_t)lparam);
        return 0;
    case WM_APP + 6: {
        uint32_t source = (uint32_t)(wparam & 0xff), operation = (uint32_t)(wparam >> 8);
        if (!selftestEnabled() || wparam > 0x8ff || operation > 8 || source >= tabs.count || (!tabs.horizontal && tabs.sidebar_width == 0)) return 0;
        float scale = GetDpiForWindow(hwnd) / 96.0f;
        const auto row = chromeTabRow(tabs, source);
        const float startX = (row.x + fminf(40, (row.width - 22) / 2)) * scale;
        const float startY = (row.y + row.height / 2) * scale;
        if (!isfinite(startX) || startX < 0 || startX > 32767 || !isfinite(scale) || scale <= 0 || startY > 32767) return 0;
        // Replay one gesture in this callback so OS-generated moves cannot interleave with capture snapshots.
        SendMessageW(hwnd, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM((uint16_t)lroundf(startX), (uint16_t)lroundf(startY)));
        uint64_t pressed = callbacks.probe(callbacks.context, 45), capturedPress = vex_window_has_pointer_capture();
        SendMessageW(hwnd, WM_MOUSEMOVE, MK_LBUTTON, lparam);
        uint64_t result = (callbacks.probe(callbacks.context, 60 + source) << 32) |
            pressed | (capturedPress << 2) | (callbacks.probe(callbacks.context, 45) << 3) |
            ((uint64_t)vex_window_has_pointer_capture() << 5) | (callbacks.probe(callbacks.context, 49) << 8);
        switch (operation) {
            case 1: SendMessageW(hwnd, WM_KEYDOWN, VK_ESCAPE, 0); break;
            case 2: SendMessageW(hwnd, WM_CAPTURECHANGED, 0, 0); break;
            case 3: SendMessageW(hwnd, WM_CANCELMODE, 0, 0); break;
            case 4: SendMessageW(hwnd, WM_KILLFOCUS, 0, 0); break;
            case 5: {
                RECT bounds;
                if (!GetWindowRect(hwnd, &bounds)) { platformError = ERROR_INVALID_WINDOW_HANDLE; DestroyWindow(hwnd); return 0; }
                UINT dpi = GetDpiForWindow(hwnd);
                SendMessageW(hwnd, WM_DPICHANGED, MAKELONG(dpi, dpi), (LPARAM)&bounds);
                break;
            }
            case 6: callbacks.action(callbacks.context, 7, source); break;
            case 7: SendMessageW(hwnd, WM_CLOSE, 0, 0); return (LRESULT)result;
            case 8: callbacks.action(callbacks.context, 4, 0); break;
        }
        LPARAM release = operation ? MAKELPARAM((uint16_t)lroundf((clientWidth - 20) * scale), (uint16_t)lroundf(20 * scale)) : lparam;
        SendMessageW(hwnd, WM_LBUTTONUP, 0, release);
        return (LRESULT)result;
    }
    case WM_APP + 7:
        return (selftestEnabled() && saveCaptureBmp()) ? 1 : 0;
    case WM_APP + 10: {
        MSG pendingChar;
        // Coalesce a keydown invalidation with its translated WM_CHAR before presenting.
        if (frameSchedule == FrameSchedule::posted && PeekMessageW(&pendingChar, hwnd, WM_CHAR, WM_SYSCHAR, PM_NOREMOVE)) {
            if (PostMessageW(hwnd, WM_APP + 10, 0, 0)) return 0;
        }
        if (frameSchedule == FrameSchedule::posted) renderScheduledFrame();
        return 0;
    }
    case WM_APP + 9:
        if (!selftestEnabled()) return 0;
        measureFrameTiming = true;
        QueryPerformanceCounter(&frameRequestCounter);
        if (wparam == 1) vex_window_defer_synchronized();
        else if (wparam == 3) invalidateOutputFrame();
        else if (wparam == 2) {
            for (int i = 0; i < 20; ++i) vex_window_invalidate();
            InvalidateRect(hwnd, nullptr, FALSE);
            UpdateWindow(hwnd);
        } else vex_window_invalidate();
        return 1;
    case WM_APP + 8:
        if (!selftestEnabled() || lparam) return 0;
        switch (wparam) {
            case 0: return renderer.ready() ? 12 : 0;
            case 1: return renderer.software() ? 1 : 0;
            case 2: return (LRESULT)renderer.framesPresented();
            case 3: return (LRESULT)rendererGeneration;
            case 4: return renderer.width();
            case 5: return renderer.height();
            case 6: return (LRESULT)(rendererDebugMessages + renderer.debugErrorCount());
            case 7:
                // Exercise the production recovery path after draining a healthy device.
                rendererFault(DXGI_ERROR_DEVICE_RESET);
                return 1;
            case 8: rendererResetOnNextResize = true; return 1;
            case 9: return renderer.debugValidationEnabled() ? 1 : 0;
            case 10: return (LRESULT)renderer.terminal.drawCalls;
            case 11: return (LRESULT)renderer.terminal.glyphHits;
            case 12: return (LRESULT)renderer.terminal.glyphMisses;
            case 13: return (LRESULT)renderer.terminal.uploadAllocations;
            case 14: return (LRESULT)renderer.terminal.uploadCapacity();
            case 15: return (LRESULT)renderer.terminal.atlasResets;
            case 16: return TerminalRenderer::atlasSize * TerminalRenderer::atlasSize;
            case 17: return (LRESULT)renderer.terminal.uploadTrims;
            case 18: return (LRESULT)renderer.ui.batches.drawCalls;
            case 19: return (LRESULT)renderer.ui.batches.glyphMisses;
            case 22: return (LRESULT)renderer.ui.batches.glyphHits;
            case 23: return (LRESULT)renderer.ui.batches.uploadAllocations;
            case 24: return (LRESULT)renderer.ui.batches.uploadCapacity();
            case 25: return TerminalRenderer::atlasSize * TerminalRenderer::atlasSize;
            case 26: return (LRESULT)renderer.ui.batches.atlasResets;
            case 27: return (LRESULT)frameRequestDelayUs;
            case 28: return (LRESULT)sceneDurationUs;
            case 50: return (LRESULT)renderer.terminal.geometryHits;
            case 51: return (LRESULT)renderer.terminal.geometryBuilds;
            case 52: return (LRESULT)renderer.terminal.geometryCapacity();
            case 53: renderer.terminal.geometryEnabled = false; return 1;
            case 54: renderer.terminal.geometryEnabled = true; return 1;
            case 55: return outputFrameTicks ? (LRESULT)(counterFrequency.QuadPart / outputFrameTicks) : 0;
            case 56: return windowChromeAnimationPending() ? 1 : 0;
            case 57: return (LRESULT)lroundf(windowChromeDiagnostics().tabSelectionX * 1000);
            case 58: return vex_window_animations_enabled() ? 1 : 0;
            case 59: return clipboardListening ? 1 : 0;
            case 60: return (LRESULT)clipboardUpdates;
            case 61: return (LRESULT)clipboardTextUpdates;
            case 62: return clipboardOwnerPid;
            case 63: return clipboardToken;
            case 64: return clipboardReadError;
            case 65: return terminalNotificationVisible() ? 1 : 0;
            case 69: return renderingSuspended ? 1 : 0;
            case 67: return (LRESULT)renderer.terminal.imageUploadCapacity();
            case 68: return (LRESULT)renderer.terminal.cachedImageCapacity();
            case 90: case 91: case 92: case 93: testTerminalNotification((uint32_t)wparam - 90); return 1;
            case 94: dismissTerminalNotification(); return 1;
            case 95: return terminalNotificationAnimationPending() || windowsUpdateAnimationPending() ? 1 : 0;
            case 96: testTerminalNotification(4); return 1;
            case 97: return GetCursor() == LoadCursorW(nullptr, MAKEINTRESOURCEW(32649)) ? 1 : 0;
            case 98: testTerminalNotification(5); return 1;
            case 99: testTerminalNotification(6); return 1;
            case 70: case 71: case 72: case 73: case 74: case 75: case 76: case 77: case 78: case 80: case 81:
                return testWindowsUpdate((uint32_t)wparam - 70);
            case 66: {
                const uint64_t token = callbacks.probe(callbacks.context, 12);
                return token <= UINT32_MAX && vex_pty_test_delay_close((uint32_t)token) ? 1 : 0;
            }
            case 40: uiVerificationMode = 1; vex_window_invalidate(); return 1;
            case 41: uiVerificationMode = 0; vex_window_invalidate(); return 1;
            case 42: uiVerificationMode = 2; vex_window_invalidate(); return 1;
            case 30: return (LRESULT)windowChromeDiagnostics().activeTabIconKey;
            case 31: return (LRESULT)windowChromeDiagnostics().focusedPaneIconKey;
            case 32: return (LRESULT)windowChromeDiagnostics().activeTabIconCount;
            case 20: case 21: {
                UINT64 bytes = 0;
                return SUCCEEDED(renderer.videoMemoryUsage(wparam == 20, bytes)) ? (LRESULT)bytes : -1;
            }
        }
        return 0;
    case WM_APP + 12: {
        if (!selftestEnabled() || wparam > 1) return 0;
        const float scale = GetDpiForWindow(hwnd) / 96.0f;
        const auto hit = notificationPointer(GET_X_LPARAM(lparam) / scale, GET_Y_LPARAM(lparam) / scale, wparam == 1);
        setNotificationCursor(hit);
        return (LRESULT)hit;
    }
    case windowsUpdateMessage:
        if (wparam == 1) callbacks.action(callbacks.context, 20, 0);
        else if (refreshWindowsUpdate()) callbacks.action(callbacks.context, 20, 0);
        return 0;
    case rendererReadyMessage:
        if (!firstFrame && frameSchedule != FrameSchedule::synchronized) {
            // WM_PAINT is lower priority than posted PTY output. Start the first real frame here.
            renderScheduledFrame();
        }
        return 0;
    case WM_CLIPBOARDUPDATE:
        clipboardRetries = 0;
        clipboardUpdated();
        return 0;
    case WM_TIMER:
        if (wparam == tooltipTimer) {
            KillTimer(hwnd, tooltipTimer); tooltipDeadline = 0;
            vex_window_invalidate();
            return 0;
        }
        if (wparam == windowsUpdateNoticeTimer) {
            expireWindowsUpdateNotice();
            return 0;
        }
        if (wparam == windowsUpdateTimer) {
            checkWindowsUpdatesAutomatically();
            return 0;
        }
        if (wparam == copyCheckTimer) {
            KillTimer(hwnd, copyCheckTimer);
            copyCheckDeadline = 0;
            if (callbacks.tick) callbacks.tick(callbacks.context);
            return 0;
        }
        if (wparam == clipboardRetryTimer) { clipboardUpdated(); return 0; }
        if (wparam == 4) { dismissTerminalNotification(); return 0; }
        if (wparam == 3) {
            KillTimer(hwnd, 3); cursorWakeArmed = false;
            callbacks.cursor_wake(callbacks.context);
        } else if (wparam == 2) {
            // DWM cloak changes (including virtual desktops) need not send WM_SHOWWINDOW.
            refreshRenderVisibility(true);
            HRESULT result = renderer.trimUnusedTerminalUploads(renderingSuspended);
            if (FAILED(result)) { rendererFault(result); return 0; }
            if (callbacks.tick) callbacks.tick(callbacks.context);
        } else if (wparam == 1 && frameSchedule == FrameSchedule::synchronized && GetTickCount64() >= frameDeadline) {
            renderScheduledFrame();
        }
        return 0;
    case WM_KEYDOWN: case WM_SYSKEYDOWN:
        if (message == WM_SYSKEYDOWN && wparam == VK_F4 && (lparam & (1LL << 29))) {
            SendMessageW(hwnd, WM_CLOSE, 0, 0);
            return 1;
        }
        hideChromeTooltip();
        nextOutputFrame = 0;
        if (terminalNotificationKey((uint32_t)wparam, currentModifiers()) || windowsUpdateKey((uint32_t)wparam, currentModifiers())) { refreshHoverCursor(hwnd); return 1; }
        if (pointerCaptureState == PointerCaptureState::armed && !(GetKeyState(VK_LBUTTON) < 0)) cancelPointerGesture();
        if (wparam == VK_ESCAPE && pressedCaptionButton) { clearCaptionPress(hwnd); return 1; }
        if (wparam == VK_ESCAPE && pressedWorkspaceButton != WorkspaceButton::none) { clearWorkspacePress(hwnd); return 1; }
        if (wparam == VK_ESCAPE && (pointerCaptureState == PointerCaptureState::armed || pointerCaptureState == PointerCaptureState::dragging)) { cancelPointerGesture(); return 1; }
        if (wparam == VK_CONTROL || wparam == VK_LCONTROL || wparam == VK_RCONTROL) refreshHoverCursor(hwnd);
        return handleKey((uint32_t)wparam, (lparam & (1LL << 30)) ? 2u : 1u, lparam) ? 1 : DefWindowProcW(hwnd, message, wparam, lparam);
    case WM_KEYUP: case WM_SYSKEYUP:
        if (wparam == VK_CONTROL || wparam == VK_LCONTROL || wparam == VK_RCONTROL) refreshHoverCursor(hwnd);
        return handleKey((uint32_t)wparam, 0u, lparam) ? 1 : DefWindowProcW(hwnd, message, wparam, lparam);
    case WM_SETFOCUS:
        if (window) refreshRenderVisibility(true);
        callbacks.cursor_activity(callbacks.context, !renderingSuspended && IsWindowVisible(hwnd) && !IsIconic(hwnd));
        return 0;
    case WM_SHOWWINDOW:
        if (window) refreshRenderVisibility(true);
        callbacks.cursor_activity(callbacks.context, !renderingSuspended && wparam && !IsIconic(hwnd) && GetFocus() == hwnd);
        break;
    case WM_KILLFOCUS:
        hideChromeTooltip();
        clearCaptionPress(hwnd);
        clearWorkspacePress(hwnd);
        notificationMouseButtons = 0;
        cancelPointerGesture(); pendingSurrogate = 0;
        if (pointerCaptureState == PointerCaptureState::cancelled && !(GetKeyState(VK_LBUTTON) < 0)) pointerCaptureState = PointerCaptureState::none;
        callbacks.cursor_activity(callbacks.context, false);
        return 0;
    case WM_CHAR: case WM_SYSCHAR: {
        hideChromeTooltip();
        uint16_t unit = (uint16_t)wparam;
        // Alt+Space keeps the Windows system menu; every other Alt character belongs to the terminal.
        const bool altChord = message == WM_SYSCHAR && (lparam & (1LL << 29));
        if (altChord && unit == L' ') {
            if (!selftestEnabled()) {
                RECT rc = {};
                GetWindowRect(hwnd, &rc);
                const float scale = GetDpiForWindow(hwnd) / 96.0f;
                showWindowSystemMenu(hwnd, rc.left + (int)(12 * scale), rc.top + (int)(44 * scale));
                return 0;
            }
            return DefWindowProcW(hwnd, message, wparam, lparam);
        }
        if (unit >= 0xd800 && unit <= 0xdbff) { pendingSurrogate = unit; return 0; }
        wchar_t text[2]; int count = 1;
        if (pendingSurrogate && unit >= 0xdc00 && unit <= 0xdfff) { text[0] = pendingSurrogate; text[1] = unit; count = 2; }
        else text[0] = unit;
        pendingSurrogate = 0;
        // Alt chords use the xterm meta convention: ESC followed by the character.
        uint8_t bytes[9];
        const int prefix = altChord ? 1 : 0;
        if (altChord) bytes[0] = 0x1b;
        int length = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text, count, (char*)bytes + prefix, (int)sizeof(bytes) - prefix, nullptr, nullptr);
        if (length > 0) {
            nextOutputFrame = 0;
            callbacks.text(callbacks.context, bytes, (size_t)(length + prefix));
        }
        return 0;
    }
    case WM_SYSCOMMAND:
        // A lone Alt tap must not park keyboard focus in the invisible system menu; Alt+Space still opens it.
        if ((wparam & 0xfff0) == SC_KEYMENU && lparam == 0) return 0;
        break;
    case WM_MOUSEWHEEL: {
        hideChromeTooltip();
        POINT point = { GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam) };
        ScreenToClient(hwnd, &point);
        float scale = GetDpiForWindow(hwnd) / 96.0f;
        if (notificationPointer(point.x / scale, point.y / scale, false) != NotificationHit::none) return 0;
        callbacks.scroll(callbacks.context, -GET_WHEEL_DELTA_WPARAM(wparam), point.x / scale, point.y / scale, currentModifiers());
        return 0;
    }
    case WM_CLOSE:
        cancelPointerGesture();
        if (wparam != 1 && callbacks.close_requested && !callbacks.close_requested(callbacks.context)) return 0;
        DestroyWindow(hwnd);
        return 0;
    case WM_SETTINGCHANGE:
        motionPreferenceKnown = false;
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    case WM_DESTROY: clearTerminalNotification(); destroyTerminalDialogs(); cancelPointerGesture(); RemoveClipboardFormatListener(hwnd); KillTimer(hwnd, 1); KillTimer(hwnd, 2); KillTimer(hwnd, 3); KillTimer(hwnd, copyCheckTimer); KillTimer(hwnd, clipboardRetryTimer); KillTimer(hwnd, tooltipTimer); tooltipDeadline = 0; copyCheckDeadline = 0; cursorWakeArmed = false; PostQuitMessage(0); return 0;
    }
    return DefWindowProcW(hwnd, message, wparam, lparam);
}

static wchar_t terminalFontFamily[128] = L"Cascadia Mono";
static HRESULT rebuildTerminalFonts(float fontSize) {
    if (!textFactory || !isfinite(fontSize)) return E_INVALIDARG;
    const float clamped = fminf(32.0f, fmaxf(9.0f, roundf(fontSize)));
    IDWriteTextFormat* newFonts[4] = {};
    float newCellWidth = 0.0f, newCellHeight = 0.0f;
    HRESULT result = createTerminalFonts(textFactory, terminalFontFamily, clamped, newFonts, newCellWidth, newCellHeight);
    if (FAILED(result)) return result;
    result = terminalLigatures.initialize(textFactory, newFonts);
    if (FAILED(result)) {
        for (auto font : newFonts) font->Release();
        return result;
    }
    clearTerminalDrawingFontCache();
    renderer.terminal.clearGlyphCache();
    for (int i = 0; i < 4; i++) {
        releaseCom(terminalFonts[i]);
        terminalFonts[i] = newFonts[i];
    }
    terminalFontSize = clamped;
    cellWidth = newCellWidth;
    cellHeight = newCellHeight;
    return S_OK;
}
extern "C" int vex_window_set_font_size(float font_size) {
    HRESULT result = rebuildTerminalFonts(font_size);
    if (FAILED(result)) return (int)result;
    if (IsWindow(window)) {
        updateWindowMetrics();
        vex_window_invalidate();
    }
    return 0;
}
extern "C" int vex_window_set_font_preferences(const uint8_t* family, float font_size) {
    wchar_t wide[128] = {};
    if (!family || !MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, reinterpret_cast<const char*>(family), -1, wide, 128)) return E_INVALIDARG;
    if (!isfinite(font_size)) return E_INVALIDARG;
    if (wcscmp(terminalFontFamily, wide) == 0 && terminalFontSize == fminf(32.0f, fmaxf(9.0f, roundf(font_size)))) return 0;
    wchar_t previous[128]; memcpy(previous, terminalFontFamily, sizeof(previous));
    memcpy(terminalFontFamily, wide, sizeof(wide));
    if (!textFactory) {
        // Startup already knows the preferences; create only the chosen fonts and grid metrics.
        terminalFontSize = fminf(32.0f, fmaxf(9.0f, roundf(font_size)));
        return 0;
    }
    int result = vex_window_set_font_size(font_size);
    if (result) memcpy(terminalFontFamily, previous, sizeof(previous));
    return result;
}
extern "C" float vex_window_font_size(void) { return terminalFontSize; }

static void loadAppIcons(HICON& outBig, HICON& outSmall) {
    outBig = nullptr;
    outSmall = nullptr;
    wchar_t path[32768];
    DWORD length = GetModuleFileNameW(nullptr, path, 32768);
    if (!length || length >= 32768) return;
    wchar_t* slash = wcsrchr(path, L'\\');
    if (!slash || (slash - path) + 12 >= 32768) return;
    wcscpy(slash + 1, L"app.ico");
    outBig = static_cast<HICON>(LoadImageW(nullptr, path, IMAGE_ICON, 32, 32, LR_LOADFROMFILE));
    outSmall = static_cast<HICON>(LoadImageW(nullptr, path, IMAGE_ICON, 16, 16, LR_LOADFROMFILE));
}

extern "C" void vex_startup_begin() { QueryPerformanceCounter(&startupCounter); QueryPerformanceFrequency(&counterFrequency); }
extern "C" int vex_window_run(VexWindowCallbacks value) {
    callbacks = value;
    startupMilestone("application ready");
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    vex_window_prepare_renderer();
    HRESULT result = rendererPrepareResult;
    if (SUCCEEDED(result)) result = D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, &drawingFactory);
    if (FAILED(result)) { releaseRenderer(); return (int)result; }
    result = DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), (IUnknown**)&textFactory);
    if (SUCCEEDED(result)) result = textFactory->CreateTextFormat(L"Segoe UI", nullptr, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 12.5f, L"en-us", &chromeFont);
    if (SUCCEEDED(result)) result = configureChromeFormat(chromeFont);
    if (SUCCEEDED(result)) result = textFactory->CreateTextFormat(L"Segoe UI", nullptr, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 12.5f, L"en-us", &notificationFont);
    if (SUCCEEDED(result)) result = configureChromeFormat(notificationFont);
    if (SUCCEEDED(result)) result = notificationFont->SetWordWrapping(DWRITE_WORD_WRAPPING_WRAP);
    if (SUCCEEDED(result)) result = createPaneTitleFont(uiMetrics.header_title_size);
    if (SUCCEEDED(result)) result = textFactory->CreateTextFormat(L"Segoe UI", nullptr, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 12.0f, L"en-us", &chromeBoldFont);
    if (SUCCEEDED(result)) result = configureChromeFormat(chromeBoldFont);
    if (SUCCEEDED(result)) result = textFactory->CreateTextFormat(L"Segoe UI", nullptr, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 10.0f, L"en-us", &badgeFont);
    if (SUCCEEDED(result)) result = configureChromeFormat(badgeFont);
    if (SUCCEEDED(result)) result = rebuildTerminalFonts(terminalFontSize);
    if (SUCCEEDED(result)) startupMilestone("fonts ready");
    HICON iconBig = nullptr, iconSmall = nullptr;
    loadAppIcons(iconBig, iconSmall);
    if (SUCCEEDED(result)) {
        WNDCLASSEXW klass = {};
        klass.cbSize = sizeof(klass); klass.style = CS_DBLCLKS; klass.lpfnWndProc = windowProcedure;
        klass.hInstance = GetModuleHandleW(nullptr); klass.lpszClassName = L"VexNativeTerminal";
        klass.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512));
        klass.hbrBackground = static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH));
        klass.hIcon = iconBig ? iconBig : LoadIconW(nullptr, MAKEINTRESOURCEW(32512));
        klass.hIconSm = iconSmall ? iconSmall : klass.hIcon;
        if (!RegisterClassExW(&klass)) platformError = (int)GetLastError();
        else {
            const float initialScale = GetDpiForSystem() / 96.0f;
            window = CreateWindowExW(0, klass.lpszClassName, L"Vex", WS_OVERLAPPEDWINDOW,
                CW_USEDEFAULT, CW_USEDEFAULT, (int)(1120 * initialScale), (int)(700 * initialScale), nullptr, nullptr, klass.hInstance, nullptr);
            if (!window) platformError = (int)GetLastError();
            else {
                renderer.setDeviceReadyNotification(window, rendererReadyMessage);
                clipboardSequence = GetClipboardSequenceNumber();
                clipboardListening = AddClipboardFormatListener(window) != FALSE;
                initializeTerminalDialogs(window, callbacks);
                initializeWindowsUpdates(window, selftestEnabled());
                if (iconBig) SendMessageW(window, WM_SETICON, ICON_BIG, reinterpret_cast<LPARAM>(iconBig));
                if (iconSmall) SendMessageW(window, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(iconSmall));
                DWORD corner = 2; DwmSetWindowAttribute(window, 33, &corner, sizeof(corner));
                applyWindowFrameTheme();
                SetWindowPos(window, nullptr, 0, 0, 0, 0, SWP_FRAMECHANGED | SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
                SetTimer(window, 2, 250, nullptr);
                SetEnvironmentVariableW(L"TERM", L"xterm-256color"); SetEnvironmentVariableW(L"COLORTERM", L"truecolor");
                startupMilestone("window ready");
                updateWindowMetrics();
                startupMilestone("workspace ready");
                const BOOL cloak = TRUE;
                startupCloaked = SUCCEEDED(DwmSetWindowAttribute(window, DWMWA_CLOAK, &cloak, sizeof(cloak)));
                if (!startupCloaked) drawWindow();
                ShowWindow(window, SW_SHOW); UpdateWindow(window);
                MSG message; BOOL status;
                while ((status = nextWindowMessage(message)) > 0) {
                    // Handle the system close chord before a modal or terminal encoder can consume it.
                    if (message.message == WM_SYSKEYDOWN && message.wParam == VK_F4 && (message.lParam & (1LL << 29))) {
                        SendMessageW(window, WM_CLOSE, 0, 0);
                        continue;
                    }
                    if (routeTerminalDialogMessage(message)) continue;
                    if (message.message == WM_KEYDOWN || message.message == WM_SYSKEYDOWN) {
                        // Do not TranslateMessage a consumed workspace chord into terminal control bytes.
                        if (DispatchMessageW(&message) != 1) TranslateMessage(&message);
                    } else {
                        TranslateMessage(&message);
                        dispatchingPtyOutput = isPtyOutput(message);
                        DispatchMessageW(&message);
                        dispatchingPtyOutput = false;
                    }
                }
                if (status < 0) platformError = (int)GetLastError();
            }
        }
    } else platformError = (int)result;
    shutdownWindowsUpdates();
    if (outputFrameTimer) { CloseHandle(outputFrameTimer); outputFrameTimer = nullptr; }
    destroyTerminalDialogs();
    if (iconBig) DestroyIcon(iconBig);
    if (iconSmall) DestroyIcon(iconSmall);
    HRESULT shutdown = releaseRenderer();
    if (FAILED(shutdown) && !WindowsRenderer::deviceLost(shutdown) && !platformError) platformError = (int)shutdown;
    releaseCom(chromeFont); releaseCom(notificationFont); releaseCom(paneTitleFont); releaseCom(chromeBoldFont); releaseCom(badgeFont);
    clearTerminalDrawingFontCache();
    for (auto& font : terminalFonts) releaseCom(font);
    releaseCom(textFactory); releaseCom(drawingFactory);
    return platformError;
}

extern "C" void vex_window_error(const char* message) {
    MessageBoxA(IsWindow(window) ? window : nullptr, message, "Vex native rewrite", MB_OK | MB_ICONERROR);
    if (IsWindow(window)) PostMessageW(window, WM_CLOSE, 1, 0);
}

extern "C" int vex_open_url(const uint8_t* bytes, size_t length) {
    if (!bytes || !length || length > 2048 || memchr(bytes, 0, length)) return ERROR_INVALID_PARAMETER;
    wchar_t wide[2049];
    int units = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, reinterpret_cast<const char*>(bytes), (int)length, wide, 2048);
    if (units <= 0) return (int)GetLastError();
    wide[units] = 0;
    if (_wcsnicmp(wide, L"https://", 8) != 0 && _wcsnicmp(wide, L"http://", 7) != 0 && _wcsnicmp(wide, L"file://", 7) != 0) {
        return ERROR_INVALID_PARAMETER;
    }
    if (selftestEnabled()) return 0;
    HINSTANCE result = ShellExecuteW(IsWindow(window) ? window : nullptr, L"open", wide, nullptr, nullptr, SW_SHOWNORMAL);
    return reinterpret_cast<INT_PTR>(result) > 32 ? 0 : ERROR_OPEN_FAILED;
}
