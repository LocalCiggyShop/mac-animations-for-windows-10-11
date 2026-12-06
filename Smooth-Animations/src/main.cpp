#include "graphics.h"

#include <dwmapi.h>
#include <oleacc.h>

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <cwchar>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

constexpr wchar_t controllerClass[] = L"SmoothAnimations.Controller";
constexpr wchar_t overlayClass[] = L"SmoothAnimations.Overlay";
constexpr wchar_t switchOverlayClass[] = L"SmoothAnimations.SwitchOverlay";
constexpr DWORD overlayStyle = WS_EX_NOREDIRECTIONBITMAP | WS_EX_LAYERED | WS_EX_TRANSPARENT |
    WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW;
constexpr wchar_t toggleMutexName[] = L"Local\\SmoothAnimations.Toggle";
constexpr wchar_t workerMutexName[] = L"Local\\SmoothAnimations.Worker";
constexpr wchar_t settingsPath[] = L"Software\\SmoothAnimations";
constexpr wchar_t nativeAnimationValue[] = L"OriginalWindowAnimation";

class Handle {
public:
    explicit Handle(HANDLE value = nullptr) : value_(value) {}
    ~Handle() { if (value_) CloseHandle(value_); }
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
    HANDLE Get() const { return value_; }
    explicit operator bool() const { return value_ != nullptr; }
private:
    HANDLE value_;
};

std::wstring SessionBackupName() {
    DWORD session = 0;
    if (!ProcessIdToSessionId(GetCurrentProcessId(), &session)) return {};
    return std::wstring(nativeAnimationValue) + L"." + std::to_wstring(session);
}

bool ClearBackup(const wchar_t* name) {
    const LSTATUS status = RegDeleteKeyValueW(HKEY_CURRENT_USER, settingsPath, name);
    return status == ERROR_SUCCESS || status == ERROR_FILE_NOT_FOUND || status == ERROR_PATH_NOT_FOUND;
}

bool RestoreNativeAnimation(const wchar_t* name) {
    DWORD original = 0;
    DWORD size = sizeof(original);
    const LSTATUS status = RegGetValueW(HKEY_CURRENT_USER, settingsPath, name,
        RRF_RT_REG_DWORD, nullptr, &original, &size);
    if (status == ERROR_FILE_NOT_FOUND || status == ERROR_PATH_NOT_FOUND) return true;
    if (status != ERROR_SUCCESS) return false;

    ANIMATIONINFO native = {sizeof(native), 0};
    if (!SystemParametersInfoW(SPI_GETANIMATION, sizeof(native), &native, 0)) return false;
    if (!native.iMinAnimate && original) {
        native.iMinAnimate = TRUE;
        if (!SystemParametersInfoW(SPI_SETANIMATION, sizeof(native), &native, SPIF_SENDCHANGE)) return false;
    }
    return ClearBackup(name);
}

class NativeAnimation {
public:
    explicit NativeAnimation(const std::wstring& backup) : backup_(backup) {}

    bool Disable() {
        ANIMATIONINFO native = {sizeof(native), 0};
        if (!SystemParametersInfoW(SPI_GETANIMATION, sizeof(native), &native, 0)) return false;
        if (!native.iMinAnimate) return true;
        constexpr DWORD original = 1;
        if (RegSetKeyValueW(HKEY_CURRENT_USER, settingsPath, backup_.c_str(),
            REG_DWORD, &original, sizeof(original)) != ERROR_SUCCESS) return false;
        active_ = true;
        native.iMinAnimate = FALSE;
        return SystemParametersInfoW(SPI_SETANIMATION, sizeof(native), &native, SPIF_SENDCHANGE);
    }

    void SettingsChanged() {
        ANIMATIONINFO native = {sizeof(native), 0};
        if (active_ && SystemParametersInfoW(SPI_GETANIMATION, sizeof(native), &native, 0) &&
            native.iMinAnimate && ClearBackup(backup_.c_str())) active_ = false;
    }

    ~NativeAnimation() { if (active_) RestoreNativeAnimation(backup_.c_str()); }

private:
    const std::wstring& backup_;
    bool active_ = false;
};

bool IsAppWindow(HWND window, bool requireVisible = true) {
    if (!window || GetAncestor(window, GA_ROOT) != window ||
        (requireVisible && !IsWindowVisible(window))) return false;
    wchar_t name[48] = {};
    GetClassNameW(window, name, static_cast<int>(std::size(name)));
    const std::wstring_view windowClass(name);
    if (windowClass == L"MultitaskingViewFrame" || windowClass == L"TaskSwitcherWnd" ||
        windowClass == L"TaskListThumbnailWnd") return false;
    DWORD process = 0;
    GetWindowThreadProcessId(window, &process);
    if (!process || process == GetCurrentProcessId()) return false;
    const LONG_PTR extended = GetWindowLongPtrW(window, GWL_EXSTYLE);
    const LONG_PTR style = GetWindowLongPtrW(window, GWL_STYLE);
    if (extended & (WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE)) return false;
    if (!(extended & WS_EX_APPWINDOW) && (GetWindow(window, GW_OWNER) || !(style & WS_CAPTION))) return false;
    DWORD cloaked = 0;
    DwmGetWindowAttribute(window, DWMWA_CLOAKED, &cloaked, sizeof(cloaked));
    return cloaked == 0;
}

struct Taskbar {
    HWND window = nullptr;
    RECT bounds = {};
    Edge edge = Edge::bottom;
};

struct TaskbarSearch {
    HMONITOR monitor;
    Taskbar taskbar;
};

BOOL CALLBACK FindTaskbarWindow(HWND window, LPARAM parameter) {
    auto& search = *reinterpret_cast<TaskbarSearch*>(parameter);
    if (MonitorFromWindow(window, MONITOR_DEFAULTTONULL) != search.monitor) return TRUE;
    wchar_t name[64] = {};
    GetClassNameW(window, name, static_cast<int>(std::size(name)));
    if (std::wstring_view(name) != L"Shell_TrayWnd" &&
        std::wstring_view(name) != L"Shell_SecondaryTrayWnd") return TRUE;
    search.taskbar.window = window;
    GetWindowRect(window, &search.taskbar.bounds);
    return FALSE;
}

Taskbar FindTaskbar(const Display& display) {
    TaskbarSearch search = {display.monitor, {}};
    EnumWindows(FindTaskbarWindow, reinterpret_cast<LPARAM>(&search));
    Taskbar& taskbar = search.taskbar;
    if (!taskbar.window) return taskbar;

    const RECT& bounds = taskbar.bounds;
    const bool horizontal = bounds.right - bounds.left >= bounds.bottom - bounds.top;
    if (horizontal) {
        taskbar.edge = bounds.top - display.bounds.top < display.bounds.bottom - bounds.bottom ?
            Edge::top : Edge::bottom;
    } else {
        taskbar.edge = bounds.left - display.bounds.left < display.bounds.right - bounds.right ?
            Edge::left : Edge::right;
    }
    return taskbar;
}

Anchor TaskbarAnchor(const Display& display, RECT window, const POINT* click = nullptr) {
    const Taskbar taskbar = FindTaskbar(display);
    const float x = click ? click->x : (window.left + window.right) * 0.5f;
    const float y = click ? click->y : (window.top + window.bottom) * 0.5f;
    if (click) return {x, y, 24, taskbar.edge};
    const RECT bar = taskbar.window ? taskbar.bounds : display.bounds;
    switch (taskbar.edge) {
        case Edge::bottom: return {x, static_cast<float>(bar.bottom - 12), 24, Edge::bottom};
        case Edge::top: return {x, static_cast<float>(bar.top + 12), 24, Edge::top};
        case Edge::right: return {static_cast<float>(bar.right - 12), y, 24, Edge::right};
        case Edge::left: return {static_cast<float>(bar.left + 12), y, 24, Edge::left};
    }
    return {x, y, 24, Edge::bottom};
}

HWND TaskListAt(POINT point) {
    // On Windows 10 Explorer puts pinned and running apps in a task-list child.
    for (HWND window = WindowFromPoint(point); window; window = GetParent(window)) {
        wchar_t name[64] = {};
        GetClassNameW(window, name, static_cast<int>(std::size(name)));
        if (std::wstring_view(name) == L"MSTaskListWClass") return window;
    }
    return nullptr;
}

bool IsTaskbarThumbnail(HWND window) {
    wchar_t name[32] = {};
    GetClassNameW(window, name, static_cast<int>(std::size(name)));
    if (std::wstring_view(name) != L"TaskListThumbnailWnd") return false;
    DWORD shell = 0, owner = 0;
    GetWindowThreadProcessId(GetShellWindow(), &shell);
    GetWindowThreadProcessId(window, &owner);
    return shell && shell == owner;
}

bool WindowFits(RECT window, RECT display) {
    return window.right - window.left >= 80 && window.bottom - window.top >= 60 &&
        window.left >= display.left && window.top >= display.top &&
        window.right <= display.right && window.bottom <= display.bottom;
}

struct WindowIdentity {
    HWND handle = nullptr;
    DWORD process = 0;
    DWORD thread = 0;

    WindowIdentity() = default;
    explicit WindowIdentity(HWND window) : handle(window) {
        if (handle) thread = GetWindowThreadProcessId(handle, &process);
    }

    bool Matches(HWND window) const {
        if (!thread || handle != window) return false;
        const WindowIdentity current(window);
        return thread == current.thread && process == current.process;
    }
};

struct Cover {
    Display display;
    DesktopFrame background;
    BackdropSamples samples;
    Anchor anchor;
    HWND previous;
    WindowIdentity expected;
    HWND taskList;
    POINT press;
    LONGLONG deadline;
    bool released = false;
    HWND candidate = nullptr;
    LONGLONG lastRead = 0;
    std::array<WindowIdentity, 32> minimized = {};
};

class SwitchPreview {
public:
    SwitchPreview() = default;
    SwitchPreview(const SwitchPreview&) = delete;
    SwitchPreview& operator=(const SwitchPreview&) = delete;
    ~SwitchPreview();

    bool Prepare(HWND target, RECT bounds, RECT original);
    void Reveal() const { ShowWindow(window_, SW_SHOWNOACTIVATE); }
    bool Advance(float progress);

private:
    HRESULT Draw(float progress);
    bool Layout(RECT bounds, RECT original);

    HWND window_ = nullptr;
    HWND target_ = nullptr;
    HTHUMBNAIL thumbnail_ = nullptr;
    RECT original_ = {};
    RECT source_ = {};
    RECT destination_ = {};
};

struct Playback {
    DesktopFrame frame;
    DesktopFrame background;
    Anchor anchor;
    WindowIdentity window;
    bool minimizing;
    LONGLONG started;
    bool settling = false;
    std::unique_ptr<SwitchPreview> live = nullptr;
};

enum class SwitchSource { taskbar, thumbnail, keyboard, direct };

struct SwitchGesture {
    SwitchSource source;
    WindowIdentity previous;
    DWORD pressedAt;
    LONGLONG expires = 0;
    POINT press = {};
    RECT thumbnail = {};
    LONGLONG releasedAt = 0;
    DWORD releaseTime = 0;
    std::optional<DWORD> nameChangedAt = {};
    WindowIdentity target = {};
};

struct WindowObservation {
    WindowIdentity window;
    LONGLONG expires = 0;
    DWORD time = 0;
};

struct WindowEvent {
    DWORD event;
    HWND window;
    DWORD milliseconds;
    POINT point = {};
};

constexpr UINT mouseDownMessage = WM_APP + 0x50;
constexpr UINT mouseUpMessage = WM_APP + 0x51;
constexpr UINT warmMouseMessage = WM_APP + 0x52;
constexpr UINT mouseDragMessage = WM_APP + 0x53;
constexpr UINT altTabMessage = WM_APP + 0x54;
constexpr UINT altReleasedMessage = WM_APP + 0x55;
constexpr UINT cancelSwitchMessage = WM_APP + 0x56;
constexpr UINT mousePressMessage = WM_APP + 0x57;
constexpr int previewMaxAgeMs = 30000;

LONGLONG EventAge(DWORD time) {
    return std::max<LONG>(0, static_cast<LONG>(GetTickCount() - time));
}

LONGLONG EventClock(DWORD time) {
    return ClockNow() - ClockMilliseconds(static_cast<int>(EventAge(time)));
}

DWORD WaitUntil(LONGLONG deadline) {
    const LONGLONG remaining = deadline - ClockNow();
    const auto ticksPerSecond = ClockMilliseconds(1000);
    return remaining <= 0 ? 0 : static_cast<DWORD>((remaining * 1000 + ticksPerSecond - 1) / ticksPerSecond);
}

RECT SurfaceBounds(const Display& display, RECT region, Anchor anchor) {
    const LONG x = static_cast<LONG>(anchor.x);
    const LONG y = static_cast<LONG>(anchor.y);
    region.left = std::min(region.left, x - 16);
    region.right = std::max(region.right, x + 16);
    region.top = std::min(region.top, y - 16);
    region.bottom = std::max(region.bottom, y + 16);
    RECT bounds = {};
    IntersectRect(&bounds, &region, &display.bounds);
    return bounds;
}

class Input {
public:
    ~Input() {
        if (thread_) {
            PostThreadMessageW(threadId_, WM_QUIT, 0, 0);
            WaitForSingleObject(thread_, INFINITE);
            CloseHandle(thread_);
        }
        if (ready_) CloseHandle(ready_);
    }

    bool Start(HWND controller) {
        controller_ = controller;
        ready_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (!ready_) return false;
        thread_ = CreateThread(nullptr, 0, ThreadMain, this, 0, &threadId_);
        if (!thread_) return false;
        const HANDLE handles[] = {ready_, thread_};
        return WaitForMultipleObjects(2, handles, FALSE, INFINITE) == WAIT_OBJECT_0;
    }

    void Refresh() {
        std::vector<RECT> areas;
        EnumWindows(FindTaskbarAreas, reinterpret_cast<LPARAM>(&areas));
        AcquireSRWLockExclusive(&areasLock_);
        warmAreas_.swap(areas);
        ++areasVersion_;
        ReleaseSRWLockExclusive(&areasLock_);
    }

private:
    static DWORD WINAPI ThreadMain(void* parameter);
    static LRESULT CALLBACK MouseHook(int code, WPARAM message, LPARAM data);
    static LRESULT CALLBACK KeyboardHook(int code, WPARAM message, LPARAM data);
    static BOOL CALLBACK FindTaskbarAreas(HWND window, LPARAM context);

    static BOOL CALLBACK FindTaskList(HWND window, LPARAM context);

    static thread_local Input* active_;
    HWND controller_ = nullptr;
    HANDLE ready_ = nullptr;
    HANDLE thread_ = nullptr;
    DWORD threadId_ = 0;
    SRWLOCK areasLock_ = SRWLOCK_INIT;
    std::vector<RECT> warmAreas_;
    unsigned areasVersion_ = 0;
    unsigned observedVersion_ = 0;
    bool pressed_ = false;
    POINT pressPoint_ = {};
    bool nearTaskbar_ = false;
    bool altSwitch_ = false;
};

thread_local Input* Input::active_ = nullptr;

BOOL CALLBACK Input::FindTaskbarAreas(HWND window, LPARAM context) {
    wchar_t name[64] = {};
    GetClassNameW(window, name, static_cast<int>(std::size(name)));
    if (std::wstring_view(name) != L"Shell_TrayWnd" &&
        std::wstring_view(name) != L"Shell_SecondaryTrayWnd") return TRUE;
    EnumChildWindows(window, FindTaskList, context);
    return TRUE;
}

BOOL CALLBACK Input::FindTaskList(HWND window, LPARAM context) {
    wchar_t name[64] = {};
    GetClassNameW(window, name, static_cast<int>(std::size(name)));
    if (std::wstring_view(name) != L"MSTaskListWClass" || !IsWindowVisible(window)) return TRUE;
    RECT bounds = {};
    if (GetWindowRect(window, &bounds) && !IsRectEmpty(&bounds)) {
        // Anticipate approaches to the app list while excluding the tray beside it.
        if (bounds.right - bounds.left >= bounds.bottom - bounds.top) InflateRect(&bounds, 0, 72);
        else InflateRect(&bounds, 72, 0);
        reinterpret_cast<std::vector<RECT>*>(context)->push_back(bounds);
    }
    return TRUE;
}

DWORD WINAPI Input::ThreadMain(void* parameter) {
    auto& input = *static_cast<Input*>(parameter);
    active_ = &input;
    const HHOOK mouse = SetWindowsHookExW(WH_MOUSE_LL, MouseHook, GetModuleHandleW(nullptr), 0);
    const HHOOK keyboard = SetWindowsHookExW(WH_KEYBOARD_LL, KeyboardHook, GetModuleHandleW(nullptr), 0);
    if (!mouse || !keyboard) {
        if (mouse) UnhookWindowsHookEx(mouse);
        if (keyboard) UnhookWindowsHookEx(keyboard);
        active_ = nullptr;
        return 1;
    }

    MSG message = {};
    PeekMessageW(&message, nullptr, 0, 0, PM_NOREMOVE);
    SetEvent(input.ready_);
    while (GetMessageW(&message, nullptr, 0, 0) > 0) {
        DispatchMessageW(&message);
    }
    UnhookWindowsHookEx(keyboard);
    UnhookWindowsHookEx(mouse);
    active_ = nullptr;
    return 0;
}

LRESULT CALLBACK Input::MouseHook(int code, WPARAM message, LPARAM data) {
    if (code == HC_ACTION && active_) {
        auto& input = *active_;
        const auto& mouse = *reinterpret_cast<const MSLLHOOKSTRUCT*>(data);
        UINT forwarded = 0;
        if (message == WM_LBUTTONDOWN) {
            input.pressed_ = true;
            input.pressPoint_ = mouse.pt;
            const auto position = (static_cast<ULONGLONG>(static_cast<DWORD>(mouse.pt.y)) << 32) |
                static_cast<DWORD>(mouse.pt.x);
            PostMessageW(input.controller_, mousePressMessage, reinterpret_cast<WPARAM>(GetForegroundWindow()),
                         static_cast<LPARAM>(position));
        } else if (message == WM_LBUTTONUP) {
            input.pressed_ = false;
            forwarded = mouseUpMessage;
        } else if (message == WM_MOUSEMOVE) {
            if (input.pressed_ && (std::abs(mouse.pt.x - input.pressPoint_.x) > 8 ||
                                   std::abs(mouse.pt.y - input.pressPoint_.y) > 8)) {
                input.pressed_ = false;
                forwarded = mouseDragMessage;
            }
            if (TryAcquireSRWLockShared(&input.areasLock_)) {
                const bool nearTaskbar = std::any_of(input.warmAreas_.begin(), input.warmAreas_.end(),
                    [&](const RECT& bounds) { return PtInRect(&bounds, mouse.pt); });
                if (!forwarded && nearTaskbar &&
                    (!input.nearTaskbar_ || input.observedVersion_ != input.areasVersion_)) {
                    forwarded = warmMouseMessage;
                }
                input.nearTaskbar_ = nearTaskbar;
                input.observedVersion_ = input.areasVersion_;
                ReleaseSRWLockShared(&input.areasLock_);
            }
        }
        if (forwarded) {
            PostMessageW(input.controller_, forwarded, static_cast<WPARAM>(mouse.pt.x),
                         static_cast<LPARAM>(mouse.pt.y));
        }
    }
    return CallNextHookEx(nullptr, code, message, data);
}

LRESULT CALLBACK Input::KeyboardHook(int code, WPARAM message, LPARAM data) {
    if (code == HC_ACTION && active_) {
        auto& input = *active_;
        const auto& key = *reinterpret_cast<const KBDLLHOOKSTRUCT*>(data);
        const bool down = message == WM_KEYDOWN || message == WM_SYSKEYDOWN;
        if (down && key.vkCode == VK_TAB && (key.flags & LLKHF_ALTDOWN)) {
            PostMessageW(input.controller_, altTabMessage, key.time,
                         input.altSwitch_ ? 0 : reinterpret_cast<LPARAM>(GetForegroundWindow()));
            input.altSwitch_ = true;
        } else if (!down && input.altSwitch_ && (key.vkCode == VK_LMENU || key.vkCode == VK_RMENU)) {
            input.altSwitch_ = false;
            PostMessageW(input.controller_, altReleasedMessage, key.time, 0);
        } else if (down && key.vkCode == VK_ESCAPE) {
            input.altSwitch_ = false;
            PostMessageW(input.controller_, cancelSwitchMessage, key.time, 0);
        }
    }
    return CallNextHookEx(nullptr, code, message, data);
}

class App {
public:
    int Run(HANDLE ready, HANDLE cancel, const std::wstring& backup);
    void OnEvent(DWORD event, HWND window, LONG object, LONG child, DWORD milliseconds);

private:
    static LRESULT CALLBACK ControlProc(HWND window, UINT message, WPARAM wparam, LPARAM lparam);
    void OnMouseDown(POINT cursor, DWORD time, HWND foregroundAtPress);
    void OnMouseUp(POINT cursor, DWORD time);
    void UpdateActivation();
    enum class SettleResult { started, transient, failed };
    SettleResult StartSettle(HWND window, const SwitchGesture* gesture, bool liveSwitch, LONGLONG deadline);
    void ForgetActivation(HWND window);
    void TrackForeground(HWND window, DWORD time);
    WindowIdentity GestureOrigin(DWORD time) const;
    void WarmDisplay(POINT cursor, DWORD time);
    bool EnsureGraphics();
    bool PrepareSurface(RECT bounds);
    void GraphicsFailed();
    DWORD WaitTime() const;
    void BeginCover(const Display& display, RECT area, Anchor anchor, DWORD time,
                    HWND expected, HWND taskList = nullptr, POINT press = {});
    void CancelCover();
    void UpdateCover(LONGLONG now);
    void Update();
    void StartMinimize(HWND window, DWORD time);
    void SnapshotForeground(bool refresh);
    void ClearPreview();
    void StopPlayback();
    void HandleEvent(const WindowEvent& event);
    void Enqueue(WindowEvent event);

    HWND controller_ = nullptr;
    HWND overlay_ = nullptr;
    HANDLE cancel_ = nullptr;
    UINT taskbarCreated_ = 0;
    WindowIdentity previewWindow_;
    WindowIdentity anchoredWindow_;
    HMONITOR anchorMonitor_ = nullptr;
    Anchor lastAnchor_ = {};
    Input input_;
    WindowIdentity lastApp_;
    WindowIdentity previousApp_;
    std::optional<DWORD> foregroundChangedAt_;
    std::optional<SwitchGesture> switch_;
    std::array<WindowObservation, 8> created_;
    size_t nextCreation_ = 0;
    std::array<WindowObservation, 8> restored_;
    size_t nextRestore_ = 0;
    HWND thumbnailWindow_ = nullptr;
    RECT thumbnailBounds_ = {};
    DWORD thumbnailHiddenAt_ = 0;
    bool thumbnailVisible_ = false;
    LONGLONG activationDue_ = 0;
    LONGLONG settleAfter_ = 0;
    std::unique_ptr<Graphics> graphics_;
    std::unique_ptr<DesktopBitmap> preview_;
    RECT previewBounds_ = {};
    LONGLONG previewCaptured_ = 0;
    LONGLONG releaseGraphicsAt_ = 0;
    LONGLONG releaseSurfaceAt_ = 0;
    LONGLONG retryGraphicsAt_ = 0;
    unsigned graphicsFailures_ = 0;
    std::optional<Cover> cover_;
    std::optional<Playback> playing_;
    LONGLONG previewDue_ = 0;
    HWND movedWindow_ = nullptr;
    HWND pendingTarget_ = nullptr;
    bool targetDestroyed_ = false;
    bool refreshAreas_ = false;
    bool displayChanged_ = false;
    bool settingsChanged_ = false;
    bool overflow_ = false;
    bool quit_ = false;
    std::array<WindowEvent, 32> events_;
    size_t firstEvent_ = 0;
    size_t eventCount_ = 0;
};

App* runningApp = nullptr;

void CALLBACK OnWindowEvent(HWINEVENTHOOK, DWORD event, HWND window, LONG object, LONG child,
                            DWORD, DWORD milliseconds) {
    if (runningApp) runningApp->OnEvent(event, window, object, child, milliseconds);
}

LRESULT CALLBACK OverlayProc(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
    if (message == WM_NCHITTEST) return HTTRANSPARENT;
    if (message == WM_MOUSEACTIVATE) return MA_NOACTIVATE;
    return DefWindowProcW(window, message, wparam, lparam);
}

SwitchPreview::~SwitchPreview() {
    if (window_) ShowWindow(window_, SW_HIDE);
    if (thumbnail_) DwmUnregisterThumbnail(thumbnail_);
    if (window_) DestroyWindow(window_);
}

bool SwitchPreview::Prepare(HWND target, RECT bounds, RECT original) {
    const LONG width = bounds.right - bounds.left;
    const LONG height = bounds.bottom - bounds.top;
    window_ = CreateWindowExW(overlayStyle | WS_EX_TOPMOST, switchOverlayClass, L"", WS_POPUP,
        bounds.left, bounds.top, width, height, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    if (!window_ || !SetLayeredWindowAttributes(window_, 0, 255, LWA_ALPHA) ||
        FAILED(DwmRegisterThumbnail(window_, target, &thumbnail_))) return false;

    target_ = target;
    return Layout(bounds, original) && SUCCEEDED(Draw(0.0f));
}

bool SwitchPreview::Layout(RECT bounds, RECT original) {
    SIZE image = {};
    if (FAILED(DwmQueryThumbnailSourceSize(thumbnail_, &image)) || image.cx <= 0 || image.cy <= 0) return false;
    original_ = original;

    // Some windows' previews include the invisible resize border in GetWindowRect.
    RECT frame = {};
    if (GetWindowRect(target_, &frame) && frame.right - frame.left == image.cx &&
        frame.bottom - frame.top == image.cy) original = frame;
    const LONG frameWidth = original.right - original.left;
    const LONG frameHeight = original.bottom - original.top;
    source_ = {
        std::max<LONG>(0, MulDiv(bounds.left - original.left, image.cx, frameWidth)),
        std::max<LONG>(0, MulDiv(bounds.top - original.top, image.cy, frameHeight)),
        std::min<LONG>(image.cx, MulDiv(bounds.right - original.left, image.cx, frameWidth)),
        std::min<LONG>(image.cy, MulDiv(bounds.bottom - original.top, image.cy, frameHeight))
    };
    destination_ = {0, 0, bounds.right - bounds.left, bounds.bottom - bounds.top};
    return !IsRectEmpty(&source_);
}

HRESULT SwitchPreview::Draw(float progress) {
    // Ease the zoom and vertical offset to zero while keeping the window edges fixed.
    const float remaining = 1.0f - progress;
    const float ease = remaining * remaining;
    const float width = static_cast<float>(source_.right - source_.left);
    const float height = static_cast<float>(source_.bottom - source_.top);
    const LONG horizontal = static_cast<LONG>(width * 0.024f * ease + 0.5f);
    const LONG top = static_cast<LONG>(height * 0.038f * ease + 0.5f);
    const LONG bottom = static_cast<LONG>(height * 0.010f * ease + 0.5f);
    const float fade = std::clamp((remaining - 0.04f) / 0.36f, 0.0f, 1.0f);

    DWM_THUMBNAIL_PROPERTIES properties = {};
    properties.dwFlags = DWM_TNP_RECTDESTINATION | DWM_TNP_RECTSOURCE | DWM_TNP_VISIBLE | DWM_TNP_OPACITY;
    properties.rcDestination = destination_;
    properties.rcSource = {source_.left + horizontal, source_.top + top,
        source_.right - horizontal, source_.bottom - bottom};
    properties.fVisible = TRUE;
    properties.opacity = static_cast<BYTE>(255.0f * fade * fade * (3.0f - 2.0f * fade));
    return DwmUpdateThumbnailProperties(thumbnail_, &properties);
}

bool SwitchPreview::Advance(float progress) {
    const RECT current = WindowBounds(target_);
    if (!EqualRect(&current, &original_)) {
        Display display;
        RECT bounds;
        if (!GetDisplay(MonitorFromWindow(target_, MONITOR_DEFAULTTONULL), display) ||
            !IntersectRect(&bounds, &current, &display.workArea) || !WindowFits(bounds, display.workArea) ||
            !Layout(bounds, current) || !SetWindowPos(window_, nullptr, bounds.left, bounds.top,
                destination_.right, destination_.bottom, SWP_NOZORDER | SWP_NOACTIVATE)) return false;
    }
    return SUCCEEDED(Draw(progress)) && SUCCEEDED(DwmFlush());
}

LRESULT CALLBACK App::ControlProc(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
    if (auto* app = runningApp) {
        if (message == WM_CLOSE || (message == WM_ENDSESSION && wparam)) {
            app->quit_ = true;
            PostQuitMessage(0);
            return 0;
        }
        if (message == mousePressMessage) {
            const auto position = static_cast<ULONGLONG>(lparam);
            app->Enqueue({message, reinterpret_cast<HWND>(wparam), static_cast<DWORD>(GetMessageTime()),
                {static_cast<LONG>(position), static_cast<LONG>(position >> 32)}});
            return 0;
        }
        if (message >= mouseDownMessage && message <= cancelSwitchMessage) {
            const DWORD time = message >= altTabMessage ? static_cast<DWORD>(wparam) :
                static_cast<DWORD>(GetMessageTime());
            app->Enqueue({message, message == altTabMessage ? reinterpret_cast<HWND>(lparam) : nullptr, time,
                          {static_cast<LONG>(wparam), static_cast<LONG>(lparam)}});
            return 0;
        }
        if (message == WM_SETTINGCHANGE) {
            app->settingsChanged_ = true;
            app->refreshAreas_ = true;
            if (wparam == SPI_SETWORKAREA) app->displayChanged_ = true;
        }
        if (message == WM_DISPLAYCHANGE || (app->taskbarCreated_ && message == app->taskbarCreated_)) {
            app->displayChanged_ = true;
            app->refreshAreas_ = true;
        }
    }
    return DefWindowProcW(window, message, wparam, lparam);
}

void App::OnMouseDown(POINT cursor, DWORD time, HWND foregroundAtPress) {
    if (playing_ && playing_->settling) StopPlayback();
    const HWND root = GetAncestor(WindowFromPoint(cursor), GA_ROOT);
    RECT popup;
    if (IsTaskbarThumbnail(root) && GetWindowRect(root, &popup) && PtInRect(&popup, cursor)) {
        thumbnailBounds_ = popup;
    } else if (!(thumbnailWindow_ && PtInRect(&thumbnailBounds_, cursor) &&
                 (thumbnailVisible_ || (EventAge(thumbnailHiddenAt_) <= 160 &&
                  static_cast<LONG>(thumbnailHiddenAt_ - time) >= 0)))) {
        SetRectEmpty(&popup);
    } else {
        popup = thumbnailBounds_;
    }

    const HWND taskList = TaskListAt(cursor);
    if (switch_ && switch_->source == SwitchSource::keyboard && !switch_->releasedAt &&
        !taskList && IsRectEmpty(&popup)) return; // The switcher also accepts a mouse selection.
    if (cover_ && cover_->taskList) CancelCover();
    switch_.reset();
    const auto origin = IsAppWindow(foregroundAtPress, false) ?
        WindowIdentity(foregroundAtPress) : GestureOrigin(time);
    const WindowIdentity previous = IsWindowVisible(origin.handle) && !IsIconic(origin.handle) ?
        origin : WindowIdentity();
    if (!IsRectEmpty(&popup)) {
        switch_ = SwitchGesture{SwitchSource::thumbnail, previous, time, 0, cursor, popup};
        return;
    }
    Display display;
    if (taskList && GetDisplay(MonitorFromPoint(cursor, MONITOR_DEFAULTTONULL), display)) {
        switch_ = SwitchGesture{SwitchSource::taskbar, previous, time, 0, cursor};
        const HWND foreground = GetForegroundWindow();
        // If Explorer has already activated an app, use its live-window transition.
        if (previous.Matches(foreground) || !IsAppWindow(foreground) || IsIconic(foreground)) {
            BeginCover(display, display.workArea, TaskbarAnchor(display, {}, &cursor), time,
                       nullptr, taskList, cursor);
        }
        return;
    }

    if (root != origin.handle && IsAppWindow(root) && !IsIconic(root)) {
        switch_ = SwitchGesture{SwitchSource::direct, origin, time, 0, cursor};
        switch_->target = WindowIdentity(root);
    }

    if (cover_ || playing_ || EventAge(time) > 35) return;
    const HWND window = GetForegroundWindow();
    if (!IsAppWindow(window)) return;
    const RECT rect = WindowBounds(window);
    const UINT dpi = GetDpiForWindow(window);
    const int buttonWidth = GetSystemMetricsForDpi(SM_CXSIZE, dpi);
    const int buttonHeight = GetSystemMetricsForDpi(SM_CYSIZE, dpi);
    if (PtInRect(&rect, cursor) && cursor.x >= rect.right - 3 * buttonWidth &&
        cursor.y <= rect.top + buttonHeight) SnapshotForeground(true);
}

void App::OnMouseUp(POINT cursor, DWORD time) {
    const auto released = EventClock(time);
    if (switch_ && switch_->source != SwitchSource::keyboard && !switch_->releasedAt) {
        if (static_cast<LONG>(time - switch_->pressedAt) < 0) return;
        const bool valid = switch_->source == SwitchSource::thumbnail ? PtInRect(&switch_->thumbnail, cursor) :
            std::abs(cursor.x - switch_->press.x) <= 8 && std::abs(cursor.y - switch_->press.y) <= 8;
        if (!valid) {
            switch_.reset();
        } else {
            switch_->releasedAt = released;
            switch_->releaseTime = time;
            switch_->expires = released + ClockMilliseconds(switch_->source == SwitchSource::direct ? 250 : 650);
            activationDue_ = ClockNow();
        }
    }
    if (cover_ && cover_->taskList && !cover_->released) {
        if (ClockNow() >= cover_->deadline || released >= cover_->deadline ||
            std::abs(cursor.x - cover_->press.x) > 8 || std::abs(cursor.y - cover_->press.y) > 8) {
            CancelCover();
        } else {
            cover_->released = true;
            cover_->deadline = std::min(cover_->deadline, released + ClockMilliseconds(155));
        }
    }
}

bool App::EnsureGraphics() {
    if (ClockNow() < retryGraphicsAt_) return false;
    if (!graphics_) {
        auto graphics = std::make_unique<Graphics>();
        if (FAILED(graphics->Initialize(overlay_))) {
            GraphicsFailed();
            return false;
        }
        graphics_ = std::move(graphics);
    }
    releaseGraphicsAt_ = ClockNow() + ClockMilliseconds(4500);
    return true;
}

bool App::PrepareSurface(RECT bounds) {
    if (FAILED(graphics_->Prepare(bounds))) {
        GraphicsFailed();
        return false;
    }
    releaseSurfaceAt_ = ClockNow() + ClockMilliseconds(200);
    return true;
}

void App::GraphicsFailed() {
    CancelCover();
    StopPlayback();
    graphics_.reset();
    releaseSurfaceAt_ = 0;
    retryGraphicsAt_ = ClockNow() + ClockMilliseconds(500);
    if (++graphicsFailures_ >= 3) quit_ = true;
}

void App::WarmDisplay(POINT cursor, DWORD time) {
    if (cover_ || playing_ || EventAge(time) > 80) return;
    if (MonitorFromPoint(cursor, MONITOR_DEFAULTTONULL)) EnsureGraphics();
}

DWORD App::WaitTime() const {
    DWORD wait = cover_ ? std::min<DWORD>(8, WaitUntil(cover_->deadline)) : INFINITE;
    if (!cover_) {
        if (graphics_) wait = WaitUntil(releaseGraphicsAt_);
        if (releaseSurfaceAt_) wait = std::min(wait, WaitUntil(releaseSurfaceAt_));
        if (previewDue_ && (!switch_ || switch_->source == SwitchSource::taskbar)) {
            wait = std::min(wait, WaitUntil(previewDue_));
        }
        if (preview_) wait = std::min(wait, WaitUntil(previewCaptured_ + ClockMilliseconds(previewMaxAgeMs)));
        if (activationDue_) wait = std::min(wait, WaitUntil(activationDue_));
        if (switch_ && switch_->expires) wait = std::min(wait, WaitUntil(switch_->expires));
    }
    return wait;
}

void App::BeginCover(const Display& display, RECT area, Anchor anchor, DWORD time,
                     HWND expected, HWND taskList, POINT press) {
    if (playing_ || cover_ || EventAge(time) > 40) return;
    const HWND foreground = GetForegroundWindow();
    const HWND visibleForeground = IsWindowVisible(foreground) && !IsIconic(foreground) ? foreground : nullptr;
    const LONGLONG deadline = EventClock(time) + ClockMilliseconds(taskList ? 260 : 145);
    Cover cover = {display, {}, {}, anchor, visibleForeground, WindowIdentity(expected), taskList, press, deadline};
    if (taskList) {
        auto slots = std::make_pair(cover.minimized.begin(), cover.minimized.end());
        EnumWindows([](HWND window, LPARAM context) -> BOOL {
            auto& range = *reinterpret_cast<decltype(slots)*>(context);
            if (IsIconic(window) && IsAppWindow(window)) *range.first++ = WindowIdentity(window);
            return range.first != range.second;
        }, reinterpret_cast<LPARAM>(&slots));
        if (slots.first == cover.minimized.begin()) return;
    }
    pendingTarget_ = expected;
    targetDestroyed_ = false;
    const auto ready = [&] {
        const HWND currentForeground = GetForegroundWindow();
        return !quit_ && !displayChanged_ && !overflow_ && !targetDestroyed_ &&
            WaitForSingleObject(cancel_, 0) == WAIT_TIMEOUT && ClockNow() < deadline &&
            (currentForeground == foreground || (expected && currentForeground == expected)) &&
            (!expected || (cover.expected.Matches(expected) && !IsWindowVisible(expected)));
    };
    if (!ready() || !EnsureGraphics() || !ready()) return;

    HRESULT status = graphics_->CaptureBackdrop(area, cover.background, cover.samples);
    if (FAILED(status)) GraphicsFailed();
    if (status != S_OK || !ready()) return;

    if (!PrepareSurface(SurfaceBounds(display, area, anchor))) return;
    if (!ready()) return;

    // Windows must omit the overlay from the candidate's desktop capture.
    DWORD affinity = WDA_NONE;
    if (!SetWindowDisplayAffinity(overlay_, WDA_EXCLUDEFROMCAPTURE) ||
        !GetWindowDisplayAffinity(overlay_, &affinity) || affinity != WDA_EXCLUDEFROMCAPTURE) {
        SetWindowDisplayAffinity(overlay_, WDA_NONE);
        return;
    }
    status = graphics_->Draw(nullptr, &cover.background);
    if (FAILED(status)) {
        SetWindowDisplayAffinity(overlay_, WDA_NONE);
        GraphicsFailed();
        return;
    }
    graphicsFailures_ = 0;
    if (!ready()) {
        SetWindowDisplayAffinity(overlay_, WDA_NONE);
        return;
    }

    cover_ = std::move(cover);
    graphics_->Reveal();
    DwmFlush();
}

void App::CancelCover() {
    if (!cover_) return;
    activationDue_ = ClockNow();
    pendingTarget_ = nullptr;
    graphics_->Hide();
    cover_.reset();
    settleAfter_ = ClockNow() + ClockMilliseconds(16);
    releaseSurfaceAt_ = ClockNow() + ClockMilliseconds(200);
    if (!SetWindowDisplayAffinity(overlay_, WDA_NONE)) graphics_.reset();
}

void App::Enqueue(WindowEvent event) {
    if (eventCount_ == events_.size()) {
        overflow_ = true;
        return;
    }
    events_[(firstEvent_ + eventCount_) % events_.size()] = event;
    ++eventCount_;
}

void App::OnEvent(DWORD event, HWND window, LONG object, LONG child, DWORD milliseconds) {
    if (event == EVENT_SYSTEM_SWITCHEND) {
        Enqueue({event, window, milliseconds});
        return;
    }
    if (object != OBJID_WINDOW || child != CHILDID_SELF) return;
    if (event == EVENT_OBJECT_CREATE && GetAncestor(window, GA_ROOT) != window) return;
    if (event == EVENT_OBJECT_LOCATIONCHANGE) {
        if (thumbnailVisible_ && window == thumbnailWindow_) {
            RECT bounds;
            if (IsWindowVisible(window) && GetWindowRect(window, &bounds) && !IsRectEmpty(&bounds))
                thumbnailBounds_ = bounds;
        }
        if (window == GetForegroundWindow()) movedWindow_ = window;
        return;
    }
    if ((event == EVENT_OBJECT_SHOW || event == EVENT_OBJECT_HIDE) && !IsTaskbarThumbnail(window)) return;
    if (event == EVENT_OBJECT_NAMECHANGE &&
        (!switch_ || switch_->source != SwitchSource::thumbnail || window != switch_->previous.handle)) return;
    if (event == EVENT_OBJECT_DESTROY) {
        if (window == pendingTarget_) targetDestroyed_ = true;
        if (window != pendingTarget_ && window != anchoredWindow_.handle &&
            window != previewWindow_.handle && window != thumbnailWindow_ &&
            (!switch_ || switch_->target.handle != window) &&
            std::none_of(created_.begin(), created_.end(),
                [window](const WindowObservation& entry) { return entry.window.handle == window; }) &&
            std::none_of(restored_.begin(), restored_.end(),
                [window](const WindowObservation& entry) { return entry.window.handle == window; }) &&
            (!cover_ || std::none_of(cover_->minimized.begin(), cover_->minimized.end(),
                [window](const WindowIdentity& entry) { return entry.handle == window; })) &&
            (!playing_ || playing_->window.handle != window) &&
            (!cover_ || (cover_->expected.handle != window && cover_->candidate != window))) return;
    }
    Enqueue({event, window, milliseconds});
}

void App::HandleEvent(const WindowEvent& event) {
    const auto window = event.window;
    const auto time = event.milliseconds;
    switch (event.event) {
        case mouseDownMessage:
        case mousePressMessage:
            OnMouseDown(event.point, time, window);
            return;
        case mouseUpMessage:
            OnMouseUp(event.point, time);
            return;
        case warmMouseMessage:
            WarmDisplay(event.point, time);
            return;
        case mouseDragMessage:
            if (cover_ && cover_->taskList && !cover_->released) CancelCover();
            if (switch_ && !switch_->releasedAt &&
                (switch_->source == SwitchSource::taskbar || switch_->source == SwitchSource::direct ||
                 (switch_->source == SwitchSource::thumbnail &&
                 !PtInRect(&switch_->thumbnail, event.point)))) switch_.reset();
            return;
        case altTabMessage:
            if (!window && switch_ && switch_->source == SwitchSource::keyboard && !switch_->releasedAt) {
                switch_->expires = EventClock(time) + ClockMilliseconds(30000);
                return;
            }
            if (cover_) CancelCover();
            if (playing_) StopPlayback();
            switch_ = SwitchGesture{SwitchSource::keyboard,
                IsAppWindow(window, false) ? WindowIdentity(window) : GestureOrigin(time), time,
                EventClock(time) + ClockMilliseconds(30000)};
            return;
        case altReleasedMessage:
        case EVENT_SYSTEM_SWITCHEND:
            if (switch_ && switch_->source == SwitchSource::keyboard && !switch_->releasedAt &&
                static_cast<LONG>(time - switch_->pressedAt) >= 0) {
                switch_->releasedAt = EventClock(time);
                switch_->expires = switch_->releasedAt + ClockMilliseconds(800);
                activationDue_ = ClockNow();
            }
            return;
        case cancelSwitchMessage:
            if (switch_ && switch_->source == SwitchSource::keyboard) {
                switch_.reset();
                activationDue_ = 0;
            }
            return;
        case EVENT_OBJECT_SHOW:
            if (GetWindowRect(window, &thumbnailBounds_)) {
                thumbnailWindow_ = window;
                thumbnailVisible_ = true;
                if (cover_ && cover_->taskList) CancelCover();
                if (switch_ && switch_->source == SwitchSource::taskbar) switch_.reset();
            }
            return;
        case EVENT_OBJECT_HIDE:
            if (thumbnailWindow_ == window) {
                thumbnailVisible_ = false;
                thumbnailHiddenAt_ = time;
                if (switch_ && switch_->source == SwitchSource::thumbnail) activationDue_ = ClockNow();
            }
            return;
        case EVENT_OBJECT_NAMECHANGE:
            if (switch_ && switch_->source == SwitchSource::thumbnail && switch_->previous.Matches(window)) {
                switch_->nameChangedAt = time;
                activationDue_ = ClockNow();
            }
            return;
        case EVENT_SYSTEM_FOREGROUND:
            if (playing_ && !playing_->minimizing &&
                playing_->window.handle != GetForegroundWindow()) StopPlayback();
            previewDue_ = ClockNow() + ClockMilliseconds(80);
            if (window == GetForegroundWindow() && IsAppWindow(window) && !IsIconic(window)) {
                TrackForeground(window, time);
                activationDue_ = ClockNow();
            }
            return;
        case EVENT_OBJECT_DESTROY:
            if (window == anchoredWindow_.handle) anchoredWindow_ = WindowIdentity();
            if (window == previewWindow_.handle) ClearPreview();
            ForgetActivation(window);
            if (cover_) {
                for (auto& entry : cover_->minimized) {
                    if (entry.handle == window) entry = {};
                }
            }
            if (window == thumbnailWindow_) {
                thumbnailVisible_ = false;
                thumbnailHiddenAt_ = time;
            }
            if (switch_ && (switch_->target.handle == window ||
                (switch_->source == SwitchSource::thumbnail && switch_->previous.handle == window))) {
                switch_.reset();
            }
            if (playing_ && playing_->window.handle == window) StopPlayback();
            if (cover_ && (cover_->expected.handle == window || cover_->candidate == window)) CancelCover();
            return;
        case EVENT_SYSTEM_MINIMIZESTART:
            for (auto& entry : restored_) {
                if (entry.window.handle == window && static_cast<LONG>(time - entry.time) >= 0)
                    entry = {};
            }
            StartMinimize(window, time);
            return;
        case EVENT_SYSTEM_MINIMIZEEND: {
            if (playing_ && !playing_->minimizing && playing_->window.Matches(window)) return;
            LASTINPUTINFO input = {sizeof(input), 0};
            if (EventAge(time) > 300 || !IsAppWindow(window, false) || !GetLastInputInfo(&input) ||
                EventAge(input.dwTime) > 350) return;
            restored_[nextRestore_] = {WindowIdentity(window), EventClock(time) + ClockMilliseconds(300), time};
            nextRestore_ = (nextRestore_ + 1) % restored_.size();
            activationDue_ = ClockNow();
            return;
        }
        case EVENT_OBJECT_CREATE:
            break;
        default:
            return;
    }

    if (!IsAppWindow(window, false)) return;
    LASTINPUTINFO input = {sizeof(input), 0};
    if (EventAge(time) > 100 || !GetLastInputInfo(&input) || EventAge(input.dwTime) > 260) return;
    created_[nextCreation_] = {WindowIdentity(window), EventClock(time) + ClockMilliseconds(600), time};
    nextCreation_ = (nextCreation_ + 1) % created_.size();
    if (window == GetForegroundWindow()) activationDue_ = ClockNow();
    // Only a still-hidden app can use a before-image safely.
    if (cover_ || playing_ || (switch_ && (switch_->source != SwitchSource::taskbar || !switch_->releasedAt)) ||
        IsWindowVisible(window) || EventAge(time) > 30) return;
    Display display;
    const RECT rect = WindowBounds(window);
    if (GetDisplay(MonitorFromWindow(window, MONITOR_DEFAULTTONULL), display) &&
        WindowFits(rect, display.workArea)) BeginCover(display, rect, TaskbarAnchor(display, rect), time, window);
}

void App::UpdateCover(LONGLONG now) {
    if (now >= cover_->deadline || targetDestroyed_) {
        CancelCover();
        return;
    }
    if (cover_->taskList && !cover_->released) return;
    const HWND window = GetForegroundWindow();
    if (window == cover_->previous || IsIconic(window) || !IsAppWindow(window)) return;
    if ((cover_->expected.handle && !cover_->expected.Matches(window)) ||
        (cover_->candidate && cover_->candidate != window)) {
        CancelCover();
        return;
    }
    if (!cover_->candidate) {
        if (cover_->taskList && std::none_of(cover_->minimized.begin(), cover_->minimized.end(),
                [window](const WindowIdentity& entry) { return entry.Matches(window); }) &&
            std::none_of(created_.begin(), created_.end(), [&](const WindowObservation& entry) {
                return switch_ && entry.expires > now && entry.window.Matches(window) &&
                    static_cast<LONG>(entry.time - switch_->pressedAt) >= 0;
            })) {
            CancelCover();
            return;
        }
        cover_->candidate = window;
        if (cover_->taskList) {
            // Let DWM compose the restored window before reading its desktop pixels.
            if (FAILED(DwmFlush()) || ClockNow() >= cover_->deadline || GetForegroundWindow() != window) {
                CancelCover();
                return;
            }
        }
    }

    const RECT rect = WindowBounds(window);
    if (!WindowFits(rect, cover_->background.bounds)) {
        // An Explorer restore can briefly report its minimized or transitional rectangle.
        if (cover_->expected.handle) CancelCover();
        return;
    }
    if (now - cover_->lastRead < ClockMilliseconds(12)) return;
    cover_->lastRead = now;

    pendingTarget_ = window;
    const WindowIdentity target(window);
    DesktopFrame frame;
    const HRESULT status = graphics_->CaptureWindow(rect, cover_->samples, frame);
    pendingTarget_ = nullptr;
    if (FAILED(status)) { GraphicsFailed(); return; }
    const RECT currentBounds = WindowBounds(window);
    if (ClockNow() >= cover_->deadline || targetDestroyed_ || displayChanged_ || quit_ ||
        !target.Matches(GetForegroundWindow()) || IsIconic(window)) {
        CancelCover();
        return;
    }
    if (status == S_FALSE || !EqualRect(&rect, &currentBounds)) return;

    if (!SetWindowDisplayAffinity(overlay_, WDA_NONE)) {
        GraphicsFailed();
        return;
    }
    anchoredWindow_ = target;
    TrackForeground(window, GetTickCount());
    anchorMonitor_ = cover_->display.monitor;
    lastAnchor_ = cover_->anchor;
    playing_ = Playback{std::move(frame), std::move(cover_->background),
                        cover_->anchor, target, false, ClockNow()};
    switch_.reset();
    ForgetActivation(window);
    cover_.reset();
}

void App::ForgetActivation(HWND window) {
    for (auto& entry : created_) {
        if (entry.window.handle == window) entry = {};
    }
    for (auto& entry : restored_) {
        if (entry.window.handle == window) entry = {};
    }
}

void App::TrackForeground(HWND window, DWORD time) {
    if (lastApp_.Matches(window)) return;
    previousApp_ = lastApp_;
    lastApp_ = WindowIdentity(window);
    foregroundChangedAt_ = time;
}

WindowIdentity App::GestureOrigin(DWORD time) const {
    // WinEvent and input posts can reach the controller in a different order.
    if (foregroundChangedAt_) {
        const LONG afterPress = static_cast<LONG>(*foregroundChangedAt_ - time);
        if (afterPress > 0 && afterPress <= 160) return previousApp_;
    }
    return lastApp_;
}

App::SettleResult App::StartSettle(HWND window, const SwitchGesture* gesture, bool liveSwitch, LONGLONG deadline) {
    Display display;
    RECT bounds = {};
    const RECT original = WindowBounds(window);
    if (!GetDisplay(MonitorFromWindow(window, MONITOR_DEFAULTTONULL), display) ||
        !IntersectRect(&bounds, &original, &display.workArea) || !WindowFits(bounds, display.workArea))
        return SettleResult::transient;

    const WindowIdentity target(window);
    pendingTarget_ = window;
    targetDestroyed_ = false;
    const auto ready = [&] {
        const RECT current = WindowBounds(window);
        return !quit_ && !displayChanged_ && !overflow_ && !targetDestroyed_ &&
            WaitForSingleObject(cancel_, 0) == WAIT_TIMEOUT && ClockNow() < deadline &&
            target.Matches(GetForegroundWindow()) && !IsIconic(window) && EqualRect(&current, &original);
    };

    const bool fromTaskbar = gesture &&
        (gesture->source == SwitchSource::taskbar || gesture->source == SwitchSource::thumbnail);
    const bool sameMonitor = fromTaskbar &&
        MonitorFromPoint(gesture->press, MONITOR_DEFAULTTONULL) == display.monitor;
    const auto rememberAnchor = [&] {
        if (!sameMonitor) return;
        anchoredWindow_ = target;
        anchorMonitor_ = display.monitor;
        lastAnchor_ = TaskbarAnchor(display, bounds);
        if (lastAnchor_.edge == Edge::bottom || lastAnchor_.edge == Edge::top)
            lastAnchor_.x = static_cast<float>(gesture->press.x);
        else
            lastAnchor_.y = static_cast<float>(gesture->press.y);
    };

    if (liveSwitch) {
        if (!ready()) return SettleResult::transient;
        auto preview = std::make_unique<SwitchPreview>();
        if (preview->Prepare(window, bounds, original)) {
            if (!ready()) return SettleResult::transient;
            ClearPreview();
            TrackForeground(window, GetTickCount());
            preview->Reveal();
            playing_ = Playback{{}, {}, {}, target, false, ClockNow(), true, std::move(preview)};
            rememberAnchor();
            return SettleResult::started;
        }
    }

    Anchor anchor = TaskbarAnchor(display, bounds);
    if (sameMonitor) {
        if (anchor.edge == Edge::bottom || anchor.edge == Edge::top) anchor.x = static_cast<float>(gesture->press.x);
        else anchor.y = static_cast<float>(gesture->press.y);
    }
    anchor.x = std::clamp(anchor.x, static_cast<float>(bounds.left), static_cast<float>(bounds.right));
    anchor.y = std::clamp(anchor.y, static_cast<float>(bounds.top), static_cast<float>(bounds.bottom));
    if (!ready()) return SettleResult::transient;
    if (!EnsureGraphics()) return SettleResult::failed;
    if (!ready()) return SettleResult::transient;
    if (!PrepareSurface(bounds)) return SettleResult::failed;
    DesktopFrame frame;
    const HRESULT status = graphics_->CaptureVisible(bounds, frame);
    if (FAILED(status)) { GraphicsFailed(); return SettleResult::failed; }
    if (status != S_OK || !ready()) return SettleResult::transient;
    TrackForeground(window, GetTickCount());
    playing_ = Playback{std::move(frame), {}, anchor, target, false, ClockNow(), true};
    rememberAnchor();
    return SettleResult::started;
}

void App::UpdateActivation() {
    const auto now = ClockNow();
    if (switch_ && switch_->expires && now >= switch_->expires) switch_.reset();
    if (!activationDue_ || now < activationDue_ || cover_) return;
    activationDue_ = 0;
    if (switch_ && !switch_->releasedAt) return;

    const HWND window = GetForegroundWindow();
    const bool app = IsAppWindow(window) && !IsIconic(window);
    const bool popup = switch_ && switch_->source == SwitchSource::thumbnail &&
        thumbnailVisible_ && IsWindowVisible(thumbnailWindow_);
    const bool tabChanged = switch_ && switch_->nameChangedAt &&
        static_cast<LONG>(*switch_->nameChangedAt - switch_->releaseTime) >= 0;
    const auto matches = [&](const WindowObservation& entry) {
        return entry.expires > now && entry.window.Matches(window);
    };
    const auto created = std::find_if(created_.begin(), created_.end(), matches);
    const auto restored = std::find_if(restored_.begin(), restored_.end(), matches);
    const bool eligible = switch_ ? (!switch_->previous.Matches(window) || tabChanged || restored != restored_.end()) :
        (created != created_.end() || restored != restored_.end());
    if (!app || popup || !eligible) {
        // Foreground and thumbnail-hide events normally wake us. Also check while
        // Explorer finishes restoring or uncloaking an already-foreground window.
        if (switch_ || (restored != restored_.end() && IsIconic(window)))
            activationDue_ = now + ClockMilliseconds(32);
        return;
    }

    if (switch_ && switch_->target.handle && !switch_->target.Matches(window)) {
        switch_.reset();
        return;
    }
    if (playing_ && !playing_->minimizing && playing_->window.Matches(window)) {
        switch_.reset();
        ForgetActivation(window);
        return;
    }
    if (playing_) StopPlayback();
    const bool newLaunch = created != created_.end() && restored == restored_.end() &&
        (!switch_ || (switch_->source == SwitchSource::taskbar &&
            static_cast<LONG>(created->time - switch_->pressedAt) >= 0));
    const bool liveSwitch = !newLaunch;
    if (now < settleAfter_ && !liveSwitch) {
        activationDue_ = settleAfter_;
        return;
    }
    const auto expires = switch_ ? switch_->expires : (created != created_.end() ? created->expires : restored->expires);
    const auto deadline = std::min(expires, now + ClockMilliseconds(165));
    const auto result = StartSettle(window, switch_ ? &*switch_ : nullptr, liveSwitch, deadline);
    pendingTarget_ = nullptr;
    if (result == SettleResult::transient && ClockNow() < deadline) {
        if (switch_) {
            switch_->target = WindowIdentity(window);
            switch_->expires = deadline;
        } else if (created != created_.end()) {
            created->expires = deadline;
        } else {
            restored->expires = deadline;
        }
        activationDue_ = ClockNow() + ClockMilliseconds(16);
        return;
    }
    switch_.reset();
    ForgetActivation(window);
}

void App::ClearPreview() {
    preview_.reset();
    previewWindow_ = WindowIdentity();
}

void App::SnapshotForeground(bool refresh) {
    const HWND window = GetForegroundWindow();
    if (!IsAppWindow(window) || IsIconic(window)) { ClearPreview(); return; }
    const WindowIdentity target(window);
    Display display;
    const RECT rect = WindowBounds(window);
    if (!GetDisplay(MonitorFromWindow(window, MONITOR_DEFAULTTONULL), display) ||
        !WindowFits(rect, display.bounds)) { ClearPreview(); return; }
    const bool sameGeometry = preview_ && previewWindow_.Matches(window) && EqualRect(&previewBounds_, &rect);
    if (sameGeometry && !refresh) return;
    if (!sameGeometry) ClearPreview();

    const auto captured = ClockNow();
    auto snapshot = CaptureDesktop(rect, 384, 288);
    const RECT currentBounds = WindowBounds(window);
    if (snapshot && !displayChanged_ && !quit_ && target.Matches(GetForegroundWindow()) &&
        !IsIconic(window) && EqualRect(&rect, &currentBounds)) {
        preview_ = std::move(snapshot);
        previewBounds_ = rect;
        previewWindow_ = target;
        previewCaptured_ = captured;
    }
}

void App::StartMinimize(HWND window, DWORD time) {
    const bool fromTaskbar = switch_ && switch_->source == SwitchSource::taskbar &&
        static_cast<LONG>(time - switch_->pressedAt) >= 0 &&
        (switch_->previous.Matches(window) || (cover_ && cover_->taskList && cover_->previous == window) ||
         previewWindow_.Matches(window));
    const bool covered = fromTaskbar && cover_ && cover_->taskList;
    POINT click = {};
    if (fromTaskbar) {
        click = switch_->press;
        switch_.reset();
        if (cover_ && cover_->taskList) CancelCover();
    }
    if (cover_ && (cover_->expected.handle == window || cover_->candidate == window)) CancelCover();
    if (playing_ && playing_->minimizing && playing_->window.Matches(window)) return;
    if (playing_ && playing_->window.handle == window) StopPlayback();
    if (playing_ || cover_ || !preview_ || !previewWindow_.Matches(window) ||
        ClockNow() - previewCaptured_ > ClockMilliseconds(previewMaxAgeMs)) return;
    const auto deadline = EventClock(time) + ClockMilliseconds(covered ? 165 : 100);
    if (ClockNow() >= deadline) return;
    Display display;
    const RECT rect = previewBounds_;
    const RECT current = WindowBounds(window);
    if ((!IsIconic(window) && !EqualRect(&rect, &current)) ||
        !GetDisplay(MonitorFromRect(&rect, MONITOR_DEFAULTTONULL), display) ||
        !WindowFits(rect, display.bounds)) return;

    Anchor anchor = TaskbarAnchor(display, rect);
    if (anchoredWindow_.Matches(window) && display.monitor == anchorMonitor_ &&
        lastAnchor_.edge == anchor.edge) anchor = lastAnchor_;
    if (fromTaskbar && MonitorFromPoint(click, MONITOR_DEFAULTTONULL) == display.monitor)
        anchor = TaskbarAnchor(display, rect, &click);
    if (!EnsureGraphics() || ClockNow() >= deadline) return;
    if (!PrepareSurface(SurfaceBounds(display, rect, anchor))) return;
    DesktopFrame frame;
    const HRESULT status = graphics_->Upload(*preview_, rect, frame);
    if (FAILED(status)) { GraphicsFailed(); return; }
    if (ClockNow() >= deadline || quit_ || displayChanged_ || !previewWindow_.Matches(window)) return;
    playing_ = Playback{std::move(frame), {}, anchor, previewWindow_, true, ClockNow()};
    ClearPreview();
}

void App::StopPlayback() {
    if (!playing_) return;
    const bool live = static_cast<bool>(playing_->live);
    if (!live) graphics_->Hide();
    playing_.reset();
    const auto now = ClockNow();
    settleAfter_ = now + ClockMilliseconds(16);
    if (!live) {
        releaseGraphicsAt_ = now + ClockMilliseconds(4500);
        releaseSurfaceAt_ = now + ClockMilliseconds(200);
    }
    previewDue_ = now + ClockMilliseconds(live ? 320 : 80);
}

void App::Update() {
    if (switch_ && switch_->source == SwitchSource::taskbar && switch_->releasedAt &&
        switch_->previous.Matches(switch_->previous.handle) && IsIconic(switch_->previous.handle)) {
        StartMinimize(switch_->previous.handle, switch_->releaseTime);
    }
    if (cover_) UpdateCover(ClockNow());
    UpdateActivation();
    if (playing_) {
        const Playback& playback = *playing_;
        const int duration = playback.live ? 155 : 215;
        const float progress = static_cast<float>(ClockNow() - playback.started) /
            static_cast<float>(ClockMilliseconds(duration));
        if (progress >= 1.0f || !playback.window.Matches(playback.window.handle) ||
            (playback.minimizing && !IsIconic(playback.window.handle) && progress > 0.25f) ||
            (!playback.minimizing && (GetForegroundWindow() != playback.window.handle ||
                                     IsIconic(playback.window.handle)))) {
            StopPlayback();
            return;
        }
        if (playback.live) {
            if (!playback.live->Advance(progress)) StopPlayback();
            return;
        }
        const float position = playback.minimizing ? 1.0f - progress : progress;
        const DesktopFrame* background = playback.background.image ? &playback.background : nullptr;
        if (FAILED(graphics_->Draw(&playback.frame, background, playback.anchor, position, playback.settling))) {
            GraphicsFailed();
        } else if (!quit_ && !displayChanged_) {
            graphicsFailures_ = 0;
            graphics_->Reveal();
        }
        return;
    }

    if (cover_) return;
    const auto now = ClockNow();
    if (releaseSurfaceAt_ && now >= releaseSurfaceAt_) {
        releaseSurfaceAt_ = 0;
        if (graphics_ && FAILED(graphics_->ReleaseSurface())) GraphicsFailed();
    }
    if (graphics_ && now >= releaseGraphicsAt_) graphics_.reset();
    if (preview_ && now >= previewCaptured_ + ClockMilliseconds(previewMaxAgeMs)) ClearPreview();
    if (previewDue_ && now >= previewDue_ && (!switch_ || switch_->source == SwitchSource::taskbar)) {
        previewDue_ = 0;
        SnapshotForeground(false);
    }
}

int App::Run(HANDLE ready, HANDLE cancel, const std::wstring& backup) {
    cancel_ = cancel;
    taskbarCreated_ = RegisterWindowMessageW(L"TaskbarCreated");
    const HINSTANCE instance = GetModuleHandleW(nullptr);
    WNDCLASSW controllerClassInfo = {};
    controllerClassInfo.hInstance = instance;
    controllerClassInfo.lpszClassName = controllerClass;
    controllerClassInfo.lpfnWndProc = ControlProc;
    WNDCLASSW overlayClassInfo = {};
    overlayClassInfo.hInstance = instance;
    overlayClassInfo.lpszClassName = overlayClass;
    overlayClassInfo.lpfnWndProc = OverlayProc;

    if (!RegisterClassW(&controllerClassInfo) || !RegisterClassW(&overlayClassInfo)) return 2;
    overlayClassInfo.lpszClassName = switchOverlayClass;
    if (!RegisterClassW(&overlayClassInfo)) return 2;
    controller_ = CreateWindowExW(WS_EX_TOOLWINDOW, controllerClass, L"", WS_POPUP,
        0, 0, 0, 0, nullptr, nullptr, instance, nullptr);
    overlay_ = CreateWindowExW(overlayStyle, overlayClass, L"", WS_POPUP,
        0, 0, 1, 1, nullptr, nullptr, instance, nullptr);
    if (!controller_ || !overlay_ || !SetLayeredWindowAttributes(overlay_, 0, 255, LWA_ALPHA)) return 2;

    runningApp = this;
    if (const HWND foreground = GetForegroundWindow(); IsAppWindow(foreground) && !IsIconic(foreground)) {
        lastApp_ = WindowIdentity(foreground);
    }
    previewDue_ = ClockNow() + ClockMilliseconds(80);
    const UINT flags = WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS;
    const std::pair<DWORD, DWORD> eventRanges[] = {
        {EVENT_SYSTEM_MINIMIZESTART, EVENT_SYSTEM_MINIMIZEEND},
        {EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_FOREGROUND},
        {EVENT_SYSTEM_SWITCHEND, EVENT_SYSTEM_SWITCHEND},
        {EVENT_OBJECT_CREATE, EVENT_OBJECT_HIDE},
        {EVENT_OBJECT_LOCATIONCHANGE, EVENT_OBJECT_NAMECHANGE}
    };
    std::array<HWINEVENTHOOK, std::size(eventRanges)> hooks;
    for (size_t i = 0; i < hooks.size(); ++i) {
        const auto [first, last] = eventRanges[i];
        hooks[i] = SetWinEventHook(first, last, nullptr, OnWindowEvent, 0, 0, flags);
    }
    input_.Refresh();
    const bool input = input_.Start(controller_);

    NativeAnimation native(backup);
    int result = 4;
    if (input && std::all_of(hooks.begin(), hooks.end(), [](HWINEVENTHOOK hook) { return hook != nullptr; }) &&
        WaitForSingleObject(cancel_, 0) == WAIT_TIMEOUT && native.Disable() &&
        WaitForSingleObject(cancel_, 0) == WAIT_TIMEOUT && SetEvent(ready)) {
        result = 0;
        while (!quit_ && WaitForSingleObject(cancel_, 0) == WAIT_TIMEOUT) {
            MSG message = {};
            for (int i = 0; i < 16 && PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE); ++i) {
                if (message.message == WM_QUIT) { quit_ = true; break; }
                TranslateMessage(&message);
                DispatchMessageW(&message);
            }
            if (quit_) break;

            if (overflow_ || displayChanged_) {
                CancelCover();
                StopPlayback();
                ClearPreview();
                anchoredWindow_ = WindowIdentity();
                switch_.reset();
                previousApp_ = WindowIdentity();
                foregroundChangedAt_.reset();
                created_ = {};
                restored_ = {};
                activationDue_ = 0;
                thumbnailWindow_ = nullptr;
                thumbnailVisible_ = false;
                if (displayChanged_) graphics_.reset();
                displayChanged_ = false;
                overflow_ = false;
                firstEvent_ = eventCount_ = 0;
                previewDue_ = ClockNow() + ClockMilliseconds(80);
            }
            if (std::exchange(refreshAreas_, false)) input_.Refresh();
            if (std::exchange(settingsChanged_, false)) native.SettingsChanged();
            for (int i = 0; i < 8 && eventCount_ && !quit_ && !displayChanged_ && !overflow_; ++i) {
                const WindowEvent event = events_[firstEvent_];
                firstEvent_ = (firstEvent_ + 1) % events_.size();
                --eventCount_;
                HandleEvent(event);
            }
            if (const HWND movedWindow = std::exchange(movedWindow_, nullptr)) {
                if (movedWindow == GetForegroundWindow() && !IsIconic(movedWindow)) {
                    const RECT bounds = WindowBounds(movedWindow);
                    if (!preview_ || !previewWindow_.Matches(movedWindow) || !EqualRect(&bounds, &previewBounds_)) {
                        previewDue_ = ClockNow() + ClockMilliseconds(80);
                    }
                }
            }
            if (quit_) break;
            if (displayChanged_ || overflow_) continue;
            Update();
            if (!playing_ && !eventCount_ && !displayChanged_ && !overflow_ && !quit_) {
                MsgWaitForMultipleObjectsEx(1, &cancel_, WaitTime(), QS_ALLINPUT, MWMO_INPUTAVAILABLE);
            }
        }
        if (graphicsFailures_ >= 3) result = 5;
    }

    runningApp = nullptr;
    for (const auto hook : hooks) {
        if (hook) UnhookWinEvent(hook);
    }
    CancelCover();
    StopPlayback();
    return result;
}

int Toggle(bool offOnly, const std::wstring& backup) {
    const Handle serial(CreateMutexW(nullptr, FALSE, toggleMutexName));
    if (!serial) return 1;
    const DWORD lock = WaitForSingleObject(serial.Get(), 15000);
    if (lock != WAIT_OBJECT_0 && lock != WAIT_ABANDONED) return 1;
    struct Unlock {
        HANDLE handle;
        ~Unlock() { ReleaseMutex(handle); }
    } unlock{serial.Get()};

    if (const HWND worker = FindWindowW(controllerClass, nullptr)) {
        DWORD pid = 0;
        GetWindowThreadProcessId(worker, &pid);
        const Handle process(pid ? OpenProcess(SYNCHRONIZE, FALSE, pid) : nullptr);
        DWORD currentPid = 0;
        GetWindowThreadProcessId(worker, &currentPid);
        if (!process || currentPid != pid || !PostMessageW(worker, WM_CLOSE, 0, 0) ||
            WaitForSingleObject(process.Get(), 8000) != WAIT_OBJECT_0 ||
            !RestoreNativeAnimation(backup.c_str()) || !RestoreNativeAnimation(nativeAnimationValue)) {
            std::fwprintf(stderr, L"Could not turn off Smooth Animations.\n");
            return 1;
        }
        std::wprintf(L"Genie effect off.\n");
        return 0;
    }

    // A worker in early startup may own its mutex before creating the controller window.
    const Handle worker(OpenMutexW(SYNCHRONIZE, FALSE, workerMutexName));
    if (worker || GetLastError() != ERROR_FILE_NOT_FOUND ||
        !RestoreNativeAnimation(backup.c_str()) || !RestoreNativeAnimation(nativeAnimationValue)) return 1;

    if (offOnly) {
        std::wprintf(L"Genie effect off.\n");
        return 0;
    }

    SECURITY_ATTRIBUTES inherit = {sizeof(inherit), nullptr, TRUE};
    const Handle ready(CreateEventW(&inherit, TRUE, FALSE, nullptr));
    const Handle cancel(CreateEventW(&inherit, TRUE, FALSE, nullptr));
    if (!ready || !cancel) return 1;
    wchar_t path[32768];
    const DWORD pathLength = GetModuleFileNameW(nullptr, path, static_cast<DWORD>(std::size(path)));
    if (!pathLength || pathLength == std::size(path)) return 1;
    std::wstring command = L"\"" + std::wstring(path) + L"\" --run " +
        std::to_wstring(reinterpret_cast<uintptr_t>(ready.Get())) + L" " +
        std::to_wstring(reinterpret_cast<uintptr_t>(cancel.Get()));

    SIZE_T attributeBytes = 0;
    InitializeProcThreadAttributeList(nullptr, 1, 0, &attributeBytes);
    if (!attributeBytes) return 1;
    auto attributes = std::make_unique<unsigned char[]>(attributeBytes);
    STARTUPINFOEXW startup = {};
    startup.StartupInfo.cb = sizeof(startup);
    startup.lpAttributeList = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attributes.get());
    if (!InitializeProcThreadAttributeList(startup.lpAttributeList, 1, 0, &attributeBytes)) return 1;
    HANDLE inheritable[] = {ready.Get(), cancel.Get()};
    PROCESS_INFORMATION child = {};
    const bool started = UpdateProcThreadAttribute(startup.lpAttributeList, 0,
        PROC_THREAD_ATTRIBUTE_HANDLE_LIST, inheritable, sizeof(inheritable), nullptr, nullptr) &&
        CreateProcessW(path, command.data(), nullptr, nullptr, TRUE,
            CREATE_NO_WINDOW | EXTENDED_STARTUPINFO_PRESENT, nullptr, nullptr, &startup.StartupInfo, &child);
    DeleteProcThreadAttributeList(startup.lpAttributeList);
    if (!started) return 1;
    const Handle process(child.hProcess);
    const Handle thread(child.hThread);

    const HANDLE readiness[] = {process.Get(), ready.Get()};
    if (WaitForMultipleObjects(2, readiness, FALSE, 10000) == WAIT_OBJECT_0 + 1) {
        std::wprintf(L"Genie effect on. Run this file again to turn it off.\n");
        return 0;
    }
    SetEvent(cancel.Get());
    if (WaitForSingleObject(process.Get(), 2500) == WAIT_OBJECT_0) {
        RestoreNativeAnimation(backup.c_str());
    }
    DWORD exitCode = 0;
    GetExitCodeProcess(process.Get(), &exitCode);
    std::fwprintf(stderr, L"Could not start Smooth Animations (status 0x%08lX).\n", exitCode);
    return 1;
}

}  // namespace

int wmain(int argc, wchar_t* argv[]) {
    const std::wstring backup = SessionBackupName();
    if (backup.empty()) return 1;
    const std::wstring_view command = argc > 1 ? argv[1] : L"--toggle";
    if (argc == 4 && command == L"--run") {
        wchar_t* endReady = nullptr;
        wchar_t* endCancel = nullptr;
        const auto readyValue = std::wcstoull(argv[2], &endReady, 10);
        const auto cancelValue = std::wcstoull(argv[3], &endCancel, 10);
        if (!readyValue || *endReady || !cancelValue || *endCancel || readyValue == cancelValue) return 1;
        const Handle ready(reinterpret_cast<HANDLE>(static_cast<uintptr_t>(readyValue)));
        const Handle cancel(reinterpret_cast<HANDLE>(static_cast<uintptr_t>(cancelValue)));
        DWORD flags = 0;
        if (!GetHandleInformation(ready.Get(), &flags) || !GetHandleInformation(cancel.Get(), &flags)) return 1;

        const Handle worker(CreateMutexW(nullptr, FALSE, workerMutexName));
        if (!worker || GetLastError() == ERROR_ALREADY_EXISTS) return 1;
        SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
        if (FAILED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED))) return 2;
        int result;
        {
            App app;
            result = app.Run(ready.Get(), cancel.Get(), backup);
        }
        CoUninitialize();
        return result;
    }
    if (argc <= 2 && (command == L"--off" || command == L"--toggle")) return Toggle(command == L"--off", backup);
    std::fwprintf(stderr, L"Usage: SmoothAnimations.exe [--toggle | --off]\n");
    return 1;
}
