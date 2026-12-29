#pragma once

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_set>
#include <utility>
#include <vector>

namespace qs {

constexpr unsigned int kWmMouseMove = 0x0200;
constexpr unsigned int kWmMButtonDown = 0x0207;
constexpr unsigned int kWmMButtonUp = 0x0208;
constexpr uint32_t kLlmhfInjected = 0x00000001;
constexpr uintptr_t kReplayExtraInfo = 0x57535153u;  // 'WSQS'

enum class MiddleMode {
    Off,
    LongPress,
    DoubleClick,
    Click,
};

MiddleMode parseMiddleMode(const std::string& mode_str);

class MiddleClickListener {
public:
    using TriggerCallback = std::function<void(uint64_t hwnd)>;
    using ReplayCallback = std::function<void(bool down, bool up)>;
    using ForegroundCallback = std::function<std::pair<uint64_t, std::string>()>;

    explicit MiddleClickListener(
        TriggerCallback on_trigger,
        ReplayCallback replay_fn = nullptr,
        ForegroundCallback fg_fn = nullptr,
        bool enable_os_hook = true);
    ~MiddleClickListener();

    MiddleClickListener(const MiddleClickListener&) = delete;
    MiddleClickListener& operator=(const MiddleClickListener&) = delete;

    void configure(MiddleMode mode, int long_press_ms, const std::vector<std::string>& excluded_apps);
    void start();
    void stop();

    // Pure event handler: returns true to swallow event, false to pass through.
    // Exposed for deterministic cross-platform unit testing.
    bool handleMouseEvent(
        unsigned int msg,
        int x,
        int y,
        uint32_t flags = 0,
        uintptr_t extra_info = 0,
        int64_t now_ms = -1);

    // Invoked by timer when long-press threshold elapses.
    void onLongPressTimeout(uint64_t generation);

private:
    void runHookLoop();
    void timerLoop();
    void startLongPressTimer(uint64_t generation, int delay_ms);
    std::pair<bool, uint64_t> checkExcluded();

    TriggerCallback on_trigger_;
    ReplayCallback replay_fn_;
    ForegroundCallback fg_fn_;
    bool enable_os_hook_ = true;

    std::mutex cfg_mu_;
    MiddleMode mode_ = MiddleMode::Off;
    int long_press_ms_ = 260;
    std::unordered_set<std::string> excluded_exes_ = {"winshun.exe"};

    std::mutex state_mu_;
    uint64_t press_gen_ = 0;
    bool button_down_ = false;
    int down_x_ = 0;
    int down_y_ = 0;
    uint64_t down_hwnd_ = 0;
    bool swallowed_down_ = false;
    bool moved_too_far_ = false;
    bool long_press_fired_ = false;
    int64_t last_click_ms_ = 0;

    std::mutex timer_mu_;
    std::condition_variable timer_cv_;
    bool timer_pending_ = false;
    uint64_t timer_gen_ = 0;
    std::chrono::steady_clock::time_point timer_deadline_;

    std::atomic<bool> running_{false};
    std::atomic<unsigned long> hook_thread_id_{0};
    std::mutex hook_ready_mu_;
    std::condition_variable hook_ready_cv_;
    std::thread hook_thread_;
    std::thread timer_thread_;
};

}  // namespace qs
