#include "engines.h"
#include "mouse_hook.h"
#include "url_utils.h"

#include <atomic>
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>
#include <chrono>
#include <filesystem>
#include <iostream>
#include <thread>

static void testUrlUtils() {
    assert(qs::normalizeDirectUrl("https://github.com/LingCore/WinShun") == "https://github.com/LingCore/WinShun");
    assert(qs::normalizeDirectUrl("github.com/LingCore/WinShun") == "https://github.com/LingCore/WinShun");
    assert(qs::normalizeDirectUrl("localhost:5173/app") == "http://localhost:5173/app");
    assert(qs::normalizeDirectUrl("192.168.1.1:8080") == "http://192.168.1.1:8080");
    assert(qs::normalizeDirectUrl("（www.baidu.com）") == "https://www.baidu.com");
    assert(!qs::normalizeDirectUrl("main.py").has_value());
    assert(!qs::normalizeDirectUrl("report.pdf").has_value());
    assert(!qs::normalizeDirectUrl("javascript:alert(1)").has_value());
    assert(!qs::normalizeDirectUrl("file:///C:/Windows/win.ini").has_value());

    auto a1 = qs::analyzeSelection("python asyncio @gh");
    assert(a1.query_text == "python asyncio");
    assert(a1.tag.has_value() && *a1.tag == "gh");
    assert(!a1.direct_url.has_value());

    auto a2 = qs::analyzeSelection("参考链接 https://github.com/LingCore/WinShun 看看");
    assert(!a2.direct_url.has_value());
    assert(a2.embedded_url.has_value() && *a2.embedded_url == "https://github.com/LingCore/WinShun");

    assert(qs::buildSearchUrl("https://www.bing.com/search?q=%s", "Win顺 快搜")
               .find("https://www.bing.com/search?q=Win") == 0);
}

static void testEngineStore() {
    auto tmp = std::filesystem::temp_directory_path() / "qs_cpp_test_engines";
    std::filesystem::remove_all(tmp);
    std::filesystem::create_directories(tmp);

    {
        qs::EngineStore store(tmp.string());
        assert(store.all().size() >= 10);
        assert(store.addEngine("小红书", "https://www.xiaohongshu.com/search_result?keyword=%s", "xhs, red", "社区").empty());
        assert(!store.addEngine("Bad", "javascript:alert(1)", "", "").empty());
    }
    {
        qs::EngineStore reloaded(tmp.string());
        auto matched = reloaded.filterByTag(std::string("xhs"));
        assert(matched.size() == 1 && matched[0].name == "小红书");
        assert(reloaded.deleteEngine(matched[0].id));
    }
    std::filesystem::remove_all(tmp);
}

static void testMouseHookStateMachine() {
    // 1. Long press swallows BOTH DOWN and UP
    {
        std::atomic<bool> triggered{false};
        std::atomic<int> replays{0};
        qs::MiddleClickListener listener(
            [&](uint64_t) { triggered.store(true); },
            [&](bool, bool) { ++replays; },
            []() { return std::pair<uint64_t, std::string>{42, "chrome.exe"}; },
            false);
        listener.configure(qs::MiddleMode::LongPress, 150, {});

        assert(listener.handleMouseEvent(qs::kWmMButtonDown, 100, 100, 0, 0, 1000) == true);
        std::this_thread::sleep_for(std::chrono::milliseconds(220));
        assert(triggered.load() == true);
        assert(listener.handleMouseEvent(qs::kWmMButtonUp, 100, 100, 0, 0, 1220) == true);
        assert(replays.load() == 0);
    }

    // 2. Short click replays a matched (DOWN, UP) pair
    {
        std::atomic<bool> replayed_pair{false};
        qs::MiddleClickListener listener(
            [](uint64_t) { assert(false); },
            [&](bool d, bool u) {
                if (d && u) replayed_pair.store(true);
            },
            []() { return std::pair<uint64_t, std::string>{42, "chrome.exe"}; },
            false);
        listener.configure(qs::MiddleMode::LongPress, 300, {});

        assert(listener.handleMouseEvent(qs::kWmMButtonDown, 100, 100, 0, 0, 1000) == true);
        assert(listener.handleMouseEvent(qs::kWmMButtonUp, 101, 101, 0, 0, 1040) == true);
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        assert(replayed_pair.load() == true);
    }

    // 3. Drag (> 8px) replays DOWN and passes real UP through
    {
        std::atomic<bool> replayed_down{false};
        qs::MiddleClickListener listener(
            [](uint64_t) { assert(false); },
            [&](bool d, bool u) {
                if (d && !u) replayed_down.store(true);
            },
            []() { return std::pair<uint64_t, std::string>{42, "chrome.exe"}; },
            false);
        listener.configure(qs::MiddleMode::LongPress, 300, {});

        assert(listener.handleMouseEvent(qs::kWmMButtonDown, 100, 100, 0, 0, 1000) == true);
        assert(listener.handleMouseEvent(qs::kWmMouseMove, 120, 100, 0, 0, 1050) == false);
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        assert(replayed_down.load() == true);
        assert(listener.handleMouseEvent(qs::kWmMButtonUp, 120, 100, 0, 0, 1100) == false);
    }

    // 4. Excluded app (winshun.exe) passes both DOWN and UP through
    {
        qs::MiddleClickListener listener(
            [](uint64_t) { assert(false); },
            [](bool, bool) { assert(false); },
            []() { return std::pair<uint64_t, std::string>{99, "winshun.exe"}; },
            false);
        listener.configure(qs::MiddleMode::LongPress, 150, {});

        assert(listener.handleMouseEvent(qs::kWmMButtonDown, 10, 10, 0, 0, 1000) == false);
        assert(listener.handleMouseEvent(qs::kWmMButtonUp, 10, 10, 0, 0, 1400) == false);
    }

    // 5. Injected events always pass through
    {
        qs::MiddleClickListener listener(
            [](uint64_t) { assert(false); },
            [](bool, bool) { assert(false); },
            []() { return std::pair<uint64_t, std::string>{42, "chrome.exe"}; },
            false);
        listener.configure(qs::MiddleMode::LongPress, 150, {});

        assert(listener.handleMouseEvent(qs::kWmMButtonDown, 10, 10, qs::kLlmhfInjected, 0, 1000) == false);
        assert(listener.handleMouseEvent(qs::kWmMButtonUp, 10, 10, 0, qs::kReplayExtraInfo, 1010) == false);
    }
}

int main() {
    testUrlUtils();
    testEngineStore();
    testMouseHookStateMachine();
    std::cout << "All C++ core tests passed!\n";
    return 0;
}
