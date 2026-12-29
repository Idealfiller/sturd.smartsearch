#include "mouse_hook.h"
#include "url_utils.h"

#include <chrono>
#include <cstdlib>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace qs {
namespace {

int64_t monotonicMs() {
    using namespace std::chrono;
    return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
}

#ifdef _WIN32
MiddleClickListener* g_active_listener = nullptr;
HHOOK g_mouse_hook = nullptr;

void defaultReplayMiddleButton(bool down, bool up) {
    INPUT inputs[2]{};
    UINT count = 0;
    if (down) {
        inputs[count].type = INPUT_MOUSE;
        inputs[count].mi.dwFlags = MOUSEEVENTF_MIDDLEDOWN;
        inputs[count].mi.dwExtraInfo = static_cast<ULONG_PTR>(kReplayExtraInfo);
        ++count;
    }
    if (up) {
        inputs[count].type = INPUT_MOUSE;
        inputs[count].mi.dwFlags = MOUSEEVENTF_MIDDLEUP;
        inputs[count].mi.dwExtraInfo = static_cast<ULONG_PTR>(kReplayExtraInfo);
        ++count;
    }
    if (count > 0) {
        SendInput(count, inputs, sizeof(INPUT));
    }
}

std::pair<uint64_t, std::string> defaultForegroundHwndAndExe() {
    HWND hwnd = GetForegroundWindow();
    if (!hwnd) return {0, ""};
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (!pid) return {reinterpret_cast<uint64_t>(hwnd), ""};

    HANDLE proc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!proc) return {reinterpret_cast<uint64_t>(hwnd), ""};

    wchar_t buf[512]{};
    DWORD len = 512;
    std::string exe;
    if (QueryFullProcessImageNameW(proc, 0, buf, &len) && len > 0) {
        std::wstring path(buf, len);
        size_t pos = path.find_last_of(L"\\/");
        std::wstring base = (pos == std::wstring::npos) ? path : path.substr(pos + 1);
        int utf8_len = WideCharToMultiByte(
            CP_UTF8, 0, base.data(), static_cast<int>(base.size()), nullptr, 0, nullptr, nullptr);
        if (utf8_len > 0) {
            exe.resize(static_cast<size_t>(utf8_len));
            WideCharToMultiByte(
                CP_UTF8, 0, base.data(), static_cast<int>(base.size()), exe.data(), utf8_len, nullptr, nullptr);
            exe = toLowerAscii(std::move(exe));
        }
    }
    CloseHandle(proc);
    return {reinterpret_cast<uint64_t>(hwnd), exe};
}

LRESULT CALLBACK lowLevelMouseProc(int nCode, WPARAM wParam, LPARAM lParam) {
    if (nCode >= 0 && g_active_listener != nullptr &&
        (wParam == WM_MBUTTONDOWN || wParam == WM_MBUTTONUP || wParam == WM_MOUSEMOVE)) {
        const auto* info = reinterpret_cast<const MSLLHOOKSTRUCT*>(lParam);
        if (g_active_listener->handleMouseEvent(
                static_cast<unsigned int>(wParam),
                info->pt.x,
                info->pt.y,
                static_cast<uint32_t>(info->flags),
                static_cast<uintptr_t>(info->dwExtraInfo))) {
            return 1;
        }
    }
    return CallNextHookEx(g_mouse_hook, nCode, wParam, lParam);
}
#else
void defaultReplayMiddleButton(bool, bool) {}
std::pair<uint64_t, std::string> defaultForegroundHwndAndExe() { return {0, ""}; }
#endif

}  // namespace

MiddleMode parseMiddleMode(const std::string& mode_str) {
    if (mode_str == "long_press") return MiddleMode::LongPress;
    if (mode_str == "double_click") return MiddleMode::DoubleClick;
    if (mode_str == "click") return MiddleMode::Click;
    return MiddleMode::Off;
}

MiddleClickListener::MiddleClickListener(
    TriggerCallback on_trigger,
    ReplayCallback replay_fn,
    ForegroundCallback fg_fn)
    : on_trigger_(std::move(on_trigger)),
      replay_fn_(replay_fn ? std::move(replay_fn) : defaultReplayMiddleButton),
      fg_fn_(fg_fn ? std::move(fg_fn) : defaultForegroundHwndAndExe) {}

MiddleClickListener::~MiddleClickListener() {
    stop();
}

void MiddleClickListener::configure(
    MiddleMode mode,
    int long_press_ms,
    const std::vector<std::string>& excluded_apps) {
    if (long_press_ms < 150) long_press_ms = 150;
    if (long_press_ms > 800) long_press_ms = 800;

    std::unordered_set<std::string> exes = {"winshun.exe"};
    for (const auto& app : excluded_apps) {
        std::string cleaned = toLowerAscii(cleanText(app));
        if (!cleaned.empty()) exes.insert(std::move(cleaned));
    }

    {
        std::lock_guard<std::mutex> lk(cfg_mu_);
        mode_ = mode;
        long_press_ms_ = long_press_ms;
        excluded_exes_ = std::move(exes);
    }

    if (mode == MiddleMode::Off) {
        stop();
    } else {
        start();
    }
}

void MiddleClickListener::start() {
#ifdef _WIN32
    if (running_.exchange(true)) return;
    hook_thread_ = std::thread(&MiddleClickListener::runHookLoop, this);
#endif
}

void MiddleClickListener::stop() {
    {
        std::lock_guard<std::mutex> lk(state_mu_);
        ++press_gen_;
        button_down_ = false;
        swallowed_down_ = false;
        long_press_fired_ = false;
    }
#ifdef _WIN32
    if (!running_.exchange(false)) return;
    unsigned long tid = hook_thread_id_.load();
    if (tid != 0) {
        PostThreadMessageW(static_cast<DWORD>(tid), WM_QUIT, 0, 0);
    }
    if (hook_thread_.joinable() && hook_thread_.get_id() != std::this_thread::get_id()) {
        hook_thread_.join();
    }
    hook_thread_id_.store(0);
#endif
}

std::pair<bool, uint64_t> MiddleClickListener::checkExcluded() {
    auto [hwnd, exe] = fg_fn_();
    std::lock_guard<std::mutex> lk(cfg_mu_);
    bool excluded = excluded_exes_.count(exe) > 0;
    return {excluded, hwnd};
}

void MiddleClickListener::startLongPressTimer(uint64_t generation, int delay_ms) {
    std::thread([this, generation, delay_ms]() {
        std::this_thread::sleep_for(std::chrono::milliseconds(delay_ms));
        onLongPressTimeout(generation);
    }).detach();
}

void MiddleClickListener::onLongPressTimeout(uint64_t generation) {
    uint64_t hwnd = 0;
    {
        std::lock_guard<std::mutex> lk(state_mu_);
        if (press_gen_ != generation || !button_down_ || moved_too_far_ || !swallowed_down_) {
            return;
        }
        long_press_fired_ = true;
        hwnd = down_hwnd_;
    }
    if (on_trigger_) {
        on_trigger_(hwnd);
    }
}

bool MiddleClickListener::handleMouseEvent(
    unsigned int msg,
    int x,
    int y,
    uint32_t flags,
    uintptr_t extra_info,
    int64_t now_ms) {
    if ((flags & kLlmhfInjected) != 0 || extra_info == kReplayExtraInfo) {
        return false;
    }

    MiddleMode mode;
    int long_ms;
    {
        std::lock_guard<std::mutex> lk(cfg_mu_);
        mode = mode_;
        long_ms = long_press_ms_;
    }
    if (mode == MiddleMode::Off) return false;

    const int64_t ts = (now_ms >= 0) ? now_ms : monotonicMs();

    if (msg == kWmMButtonDown) {
        auto [excluded, hwnd] = checkExcluded();
        uint64_t gen = 0;
        bool swallow = false;
        {
            std::lock_guard<std::mutex> lk(state_mu_);
            gen = ++press_gen_;
            button_down_ = true;
            down_x_ = x;
            down_y_ = y;
            down_hwnd_ = hwnd;
            moved_too_far_ = false;
            long_press_fired_ = false;
            swallowed_down_ = false;

            if (!excluded && mode == MiddleMode::LongPress) {
                swallowed_down_ = true;
                swallow = true;
            }
        }
        if (swallow) {
            startLongPressTimer(gen, long_ms);
            return true;
        }
        return false;
    }

    if (msg == kWmMouseMove) {
        bool replay_down = false;
        {
            std::lock_guard<std::mutex> lk(state_mu_);
            if (button_down_ && !moved_too_far_) {
                if (std::abs(x - down_x_) > 8 || std::abs(y - down_y_) > 8) {
                    moved_too_far_ = true;
                    ++press_gen_;  // cancel pending long-press timer
                    if (swallowed_down_ && !long_press_fired_) {
                        swallowed_down_ = false;
                        replay_down = true;
                    }
                }
            }
        }
        if (replay_down) {
            std::thread([fn = replay_fn_]() { fn(true, false); }).detach();
        }
        return false;
    }

    if (msg == kWmMButtonUp) {
        bool swallow_up = false;
        bool replay_pair = false;
        bool should_trigger = false;
        uint64_t trigger_hwnd = 0;

        {
            std::lock_guard<std::mutex> lk(state_mu_);
            ++press_gen_;
            bool was_swallowed = swallowed_down_;
            bool was_long_fired = long_press_fired_;
            bool moved = moved_too_far_;
            uint64_t hwnd = down_hwnd_;

            button_down_ = false;
            swallowed_down_ = false;
            long_press_fired_ = false;

            if (was_swallowed) {
                swallow_up = true;
                if (!was_long_fired && !moved) {
                    replay_pair = true;
                }
            } else if (!moved && (mode == MiddleMode::Click || mode == MiddleMode::DoubleClick)) {
                if (mode == MiddleMode::Click) {
                    should_trigger = true;
                    trigger_hwnd = hwnd;
                } else if (ts - last_click_ms_ <= 350) {
                    last_click_ms_ = 0;
                    should_trigger = true;
                    trigger_hwnd = hwnd;
                } else {
                    last_click_ms_ = ts;
                }
            }
        }

        if (replay_pair) {
            std::thread([fn = replay_fn_]() { fn(true, true); }).detach();
        } else if (should_trigger) {
            std::thread([this, trigger_hwnd]() {
                auto [excluded, fg_hwnd] = checkExcluded();
                if (!excluded && on_trigger_) {
                    on_trigger_(fg_hwnd ? fg_hwnd : trigger_hwnd);
                }
            }).detach();
        }
        return swallow_up;
    }

    return false;
}

void MiddleClickListener::runHookLoop() {
#ifdef _WIN32
    hook_thread_id_.store(GetCurrentThreadId());
    g_active_listener = this;
    g_mouse_hook = SetWindowsHookExW(WH_MOUSE_LL, lowLevelMouseProc, nullptr, 0);
    if (!g_mouse_hook) {
        g_active_listener = nullptr;
        running_.store(false);
        return;
    }

    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    UnhookWindowsHookEx(g_mouse_hook);
    g_mouse_hook = nullptr;
    g_active_listener = nullptr;
#endif
}

}  // namespace qs
