#include "engines.h"
#include "mouse_hook.h"
#include "url_utils.h"
#include "winshun.h"

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace {

constexpr const char* kPanelWinId = "quicksearch";
constexpr const char* kSettingsWinId = "settings";

using winshun::ActionRequest;
using winshun::Effects;
using winshun::Item;
using winshun::Json;
using winshun::Query;

using JObject = Json::Object;
using JArray = Json::Array;

std::string jsonStr(const Json& obj, const std::string& key, const std::string& fallback = "") {
    if (!obj.isObject() || !obj.has(key.c_str())) return fallback;
    const Json& v = obj[key];
    return v.isString() ? v.toString() : fallback;
}

bool jsonBool(const Json& obj, const std::string& key, bool fallback = false) {
    if (!obj.isObject() || !obj.has(key.c_str())) return fallback;
    const Json& v = obj[key];
    return v.isBool() ? v.toBool(fallback) : fallback;
}

int jsonInt(const Json& obj, const std::string& key, int fallback = 0) {
    if (!obj.isObject() || !obj.has(key.c_str())) return fallback;
    const Json& v = obj[key];
    return v.isNumber() ? static_cast<int>(v.toInt(fallback)) : fallback;
}

std::vector<std::string> splitCommaList(const std::string& raw) {
    std::vector<std::string> out;
    std::string cur;
    for (size_t i = 0; i <= raw.size(); ++i) {
        bool sep = (i == raw.size() || raw[i] == ',');
        if (!sep && i + 2 < raw.size() && raw.compare(i, 3, "，") == 0) {
            sep = true;
            i += 2;
        }
        if (sep) {
            std::string tok = qs::cleanText(cur);
            if (!tok.empty()) out.push_back(std::move(tok));
            cur.clear();
        } else {
            cur.push_back(raw[i]);
        }
    }
    return out;
}

class QuickSearchPlugin final : public winshun::Plugin {
public:
    QuickSearchPlugin()
        : mouse_listener_([this](uint64_t hwnd) { onMiddleClickTriggered(hwnd); }) {}

    ~QuickSearchPlugin() override {
        stopWorkers();
    }

protected:
    void initialized() override {
        {
            std::lock_guard<std::mutex> lk(store_mu_);
            store_ = std::make_unique<qs::EngineStore>(dataDir());
        }
        applyRuntimeConfig();
    }

    void settingsChanged(const Json&) override {
        applyRuntimeConfig();
    }

    void shuttingDown() override {
        stopWorkers();
    }

    void hotkey(const std::string& key) override {
        std::string hk_direct = qs::toLowerAscii(qs::cleanText(jsonStr(settings(), "hotkey_direct")));
        bool is_direct = !hk_direct.empty() && qs::toLowerAscii(qs::cleanText(key)) == hk_direct;
        spawnTriggerWorker(is_direct ? "direct" : "panel", 0);
    }

    void showSettings() override {
        openSettingsWindow();
    }

    std::vector<Item> query(const Query& q) override {
        ensureStore();
        std::string text = qs::cleanText(q.text);
        if (text.empty()) {
            return buildEmptyItems();
        }

        auto analysis = qs::analyzeSelection(text);
        std::vector<Item> items;

        if (analysis.direct_url) {
            Item direct("qs:direct-url",
                        t("直达网址：" + *analysis.direct_url, "Open URL: " + *analysis.direct_url),
                        t("按 Enter 直接用默认浏览器访问", "Press Enter to open in default browser"));
            direct.withIcon("ph:arrow-square-out")
                  .withUrl(*analysis.direct_url)
                  .withCopy(*analysis.direct_url);
            items.push_back(std::move(direct));
        }

        if (analysis.embedded_url) {
            Item emb("qs:embedded-url",
                     t("访问文中链接：" + *analysis.embedded_url, "Open link: " + *analysis.embedded_url),
                     t("已从文本中提取网址，Enter 直接打开", "Extracted URL from text"));
            emb.withIcon("ph:link")
               .withUrl(*analysis.embedded_url)
               .withCopy(*analysis.embedded_url);
            items.push_back(std::move(emb));
        }

        std::vector<qs::SearchEngine> engines;
        {
            std::lock_guard<std::mutex> lk(store_mu_);
            engines = store_->filterByTag(analysis.tag);
            if (!analysis.tag && !engines.empty()) {
                auto def = store_->resolveDefault(jsonStr(settings(), "default_engine", "bing"));
                std::vector<qs::SearchEngine> ordered;
                ordered.push_back(def);
                for (const auto& e : engines) {
                    if (e.id != def.id) ordered.push_back(e);
                }
                engines = std::move(ordered);
            }
        }

        std::string search_text = analysis.query_text.empty() ? analysis.cleaned_text : analysis.query_text;
        for (const auto& eng : engines) {
            std::string url = eng.renderUrl(search_text);
            std::string alias_hint = eng.aliases.empty() ? "" : ("@" + eng.aliases.front() + " · ");
            Item it("qs:eng:" + eng.id,
                    t(eng.name + " 搜索：" + search_text, "Search " + eng.name + ": " + search_text),
                    alias_hint + eng.group + " · " + url);
            it.withIcon(eng.siteIcon())
              .withUrl(url)
              .withCopy(url)
              .withData(JObject{
                  {"kind", "engine"},
                  {"engine_id", eng.id},
                  {"group", eng.group},
                  {"query", search_text},
                  {"url", url},
              });
            items.push_back(std::move(it));
        }
        return items;
    }

    Effects action(const ActionRequest& req) override {
        ensureStore();
        if (req.trigger == "status") {
            if (req.action == "status:panel") openQuickPanel("");
            else if (req.action == "status:manage") openSettingsWindow();
            return {};
        }

        std::string item_id = jsonStr(req.item, "id");
        Json data = (req.item.isObject() && req.item.has("data")) ? req.item["data"] : Json(JObject{});
        std::string kind = jsonStr(data, "kind");

        if (item_id == "qs:panel" || kind == "open_panel") {
            openQuickPanel("");
            return {winshun::effect::hide()};
        }
        if (item_id == "qs:manage" || kind == "open_settings") {
            openSettingsWindow();
            return {winshun::effect::hide()};
        }
        if (item_id == "qs:toggle-middle" || kind == "toggle_middle") {
            std::string new_mode = toggleMiddleMode();
            return {
                winshun::effect::notify(t("鼠标中键触发已切换为：" + new_mode, "Middle-click mode: " + new_mode)),
                winshun::effect::hide(),
            };
        }

        if (kind == "engine") {
            std::string url = jsonStr(data, "url");
            std::string query_text = jsonStr(data, "query");
            std::string group = jsonStr(data, "group");

            if (req.action == "copy_url") {
                return {
                    winshun::effect::copy(url),
                    winshun::effect::notify(t("已复制搜索网址", "Copied search URL")),
                    winshun::effect::hide(),
                };
            }
            if (req.action == "open_group") {
                std::vector<qs::SearchEngine> batch;
                {
                    std::lock_guard<std::mutex> lk(store_mu_);
                    for (const auto& e : store_->activeEngines()) {
                        if (e.group == group && batch.size() < 6) batch.push_back(e);
                    }
                }
                for (const auto& eng : batch) {
                    openBrowserUrl(eng.renderUrl(query_text));
                }
                return {
                    winshun::effect::notify(
                        t("已批量打开「" + group + "」分组 " + std::to_string(batch.size()) + " 个引擎",
                          "Opened " + std::to_string(batch.size()) + " engines in " + group)),
                    winshun::effect::hide(),
                };
            }
            if (!url.empty()) {
                return {winshun::effect::openUrl(url), winshun::effect::hide()};
            }
        }

        // Fallback for items carrying declarative open.url (e.g. explicit action ids).
        if (req.item.isObject() && req.item["open"].isObject()) {
            std::string open_url = jsonStr(req.item["open"], "url");
            if (!open_url.empty()) {
                return {winshun::effect::openUrl(open_url), winshun::effect::hide()};
            }
        }
        return {winshun::effect::hide()};
    }

    void uiEvent(const Json& ev) override {
        std::string win_id = jsonStr(ev, "windowId", kPanelWinId);
        if (win_id == kSettingsWinId) {
            handleSettingsUiEvent(ev);
        } else {
            handlePanelUiEvent(ev);
        }
    }

private:
    bool isZh() const {
        std::string loc = qs::toLowerAscii(locale());
        return loc.empty() || loc.rfind("zh", 0) == 0;
    }

    std::string t(const std::string& zh, const std::string& en) const {
        return isZh() ? zh : en;
    }

    void ensureStore() {
        std::lock_guard<std::mutex> lk(store_mu_);
        if (!store_) {
            store_ = std::make_unique<qs::EngineStore>(dataDir());
        }
    }

    void stopWorkers() {
        stopping_.store(true);
        mouse_listener_.stop();
        std::lock_guard<std::mutex> lk(worker_mu_);
        if (worker_thread_.joinable()) {
            worker_thread_.join();
        }
    }

    void applyRuntimeConfig() {
        Json cfg = settings();
        std::vector<std::string> hotkeys;
        for (const char* k : {"hotkey_panel", "hotkey_direct"}) {
            std::string val = qs::cleanText(jsonStr(cfg, k));
            if (!val.empty() && std::find(hotkeys.begin(), hotkeys.end(), val) == hotkeys.end()) {
                hotkeys.push_back(val);
            }
        }
        if (jsonBool(capabilities(), "hostHotkeys", false)) {
            registerHotkeys(hotkeys);
        }

        std::string mode_str = jsonStr(cfg, "middle_click_mode", "long_press");
        int long_ms = jsonInt(cfg, "middle_long_press_ms", 260);
        auto excluded = splitCommaList(jsonStr(cfg, "excluded_apps", "mstsc.exe"));
        mouse_listener_.configure(qs::parseMiddleMode(mode_str), long_ms, excluded);

        updateStatusLine(mode_str, hotkeys);
    }

    void updateStatusLine(const std::string& mode_str, const std::vector<std::string>& hotkeys) {
        std::string hk;
        for (size_t i = 0; i < hotkeys.size(); ++i) {
            if (i > 0) hk += " / ";
            hk += hotkeys[i];
        }
        if (hk.empty()) hk = t("未设快捷键", "No hotkeys");

        std::string mode_label = t("中键已关闭", "Middle-click off");
        if (mode_str == "long_press") mode_label = t("长按中键就绪", "Long-press middle ready");
        else if (mode_str == "double_click") mode_label = t("双击中键就绪", "Double-click middle ready");
        else if (mode_str == "click") mode_label = t("单击中键就绪", "Single-click middle ready");

        std::vector<std::pair<std::string, std::string>> actions = {
            {"status:panel", t("打开快搜", "Open Panel")},
            {"status:manage", t("管理引擎", "Engines")},
        };
        status(hk + " · " + mode_label, -1.0, "ok", actions);
    }

    void onMiddleClickTriggered(uint64_t hwnd) {
        if (stopping_.load()) return;
        std::string action_mode = jsonStr(settings(), "middle_click_action", "panel");
        spawnTriggerWorker(action_mode, hwnd);
    }

    void spawnTriggerWorker(std::string mode, uint64_t hwnd) {
        if (stopping_.load() || trigger_busy_.exchange(true)) return;
        std::lock_guard<std::mutex> lk(worker_mu_);
        if (worker_thread_.joinable()) {
            worker_thread_.join();
        }
        worker_thread_ = std::thread([this, mode = std::move(mode), hwnd]() {
            handleSelectionTrigger(mode, hwnd);
            trigger_busy_.store(false);
        });
    }

    std::string readSelectedText(uint64_t hwnd) {
        Json args = JObject{};
        if (hwnd != 0) args.set("window", static_cast<unsigned long long>(hwnd));
        if (jsonBool(settings(), "use_clipboard_fallback", true)) args.set("copy", true);
        Json res = tool("selected_text", args);
        return qs::cleanText(jsonStr(res, "text"));
    }

    bool openBrowserUrl(const std::string& url) {
        if (url.empty()) return false;
        std::string lower = qs::toLowerAscii(url);
        if (lower.rfind("http://", 0) != 0 && lower.rfind("https://", 0) != 0 &&
            lower.rfind("mailto:", 0) != 0) {
            return false;
        }
        tool("open_url", JObject{{"url", url}});
        return true;
    }

    void handleSelectionTrigger(const std::string& mode, uint64_t hwnd) {
        ensureStore();
        Json cfg = settings();
        bool auto_open_url = jsonBool(cfg, "auto_open_url", true);
        std::string selected = readSelectedText(hwnd);
        auto analysis = qs::analyzeSelection(selected);

        if (analysis.direct_url && (auto_open_url || mode == "direct")) {
            if (openBrowserUrl(*analysis.direct_url)) {
                notifyUser(t("正在访问：" + *analysis.direct_url, "Opening: " + *analysis.direct_url));
            }
            return;
        }

        if (mode == "direct") {
            std::string q = analysis.query_text.empty() ? analysis.cleaned_text : analysis.query_text;
            if (!q.empty()) {
                qs::SearchEngine eng;
                {
                    std::lock_guard<std::mutex> lk(store_mu_);
                    auto filtered = store_->filterByTag(analysis.tag);
                    if (analysis.tag && !filtered.empty()) {
                        eng = filtered.front();
                    } else {
                        eng = store_->resolveDefault(jsonStr(cfg, "default_engine", "bing"));
                    }
                }
                if (openBrowserUrl(eng.renderUrl(q))) {
                    notifyUser(t("已用 " + eng.name + " 搜索：" + q,
                                 "Searching on " + eng.name + ": " + q));
                }
                return;
            }
            openQuickPanel("");
            return;
        }

        openQuickPanel(analysis.cleaned_text);
    }

    std::vector<Item> buildEmptyItems() {
        std::string mode = jsonStr(settings(), "middle_click_mode", "long_press");
        std::vector<Item> items;

        Item panel("qs:panel",
                   t("打开快搜面板", "Open Quick Search Panel"),
                   t("输入关键词或网址，多引擎一键直达", "Multi-engine quick search panel"));
        panel.withIcon("ph:magnifying-glass").favoritable().withData(JObject{{"kind", "open_panel"}});
        items.push_back(std::move(panel));

        Item manage("qs:manage",
                    t("管理自定义搜索引擎", "Manage Search Engines"),
                    t("添加、删除或重置搜索引擎列表", "Add, delete, or reset engines"));
        manage.withIcon("ph:sliders-horizontal").favoritable().withData(JObject{{"kind", "open_settings"}});
        items.push_back(std::move(manage));

        Item toggle("qs:toggle-middle",
                    mode != "off" ? t("暂停鼠标中键触发", "Disable middle-click trigger")
                                  : t("启用鼠标中键长按触发", "Enable middle-click trigger"),
                    t("当前模式：" + mode, "Current mode: " + mode));
        toggle.withIcon("ph:mouse-middle-click").favoritable().withData(JObject{{"kind", "toggle_middle"}});
        items.push_back(std::move(toggle));

        std::lock_guard<std::mutex> lk(store_mu_);
        auto active = store_->activeEngines();
        size_t limit = std::min<size_t>(active.size(), 8);
        for (size_t i = 0; i < limit; ++i) {
            const auto& eng = active[i];
            std::string home_url = eng.home.empty() ? eng.renderUrl("") : eng.home;
            std::string alias_hint = eng.aliases.empty() ? "" : ("@" + eng.aliases.front() + " · ");
            Item h("qs:home:" + eng.id, t("打开 " + eng.name, "Open " + eng.name), alias_hint + home_url);
            h.withIcon(eng.siteIcon()).withUrl(home_url).withCopy(home_url);
            items.push_back(std::move(h));
        }
        return items;
    }

    std::string toggleMiddleMode() {
        std::string current = jsonStr(settings(), "middle_click_mode", "long_press");
        std::string next = (current != "off") ? "off" : "long_press";
        updateSettings(JObject{{"middle_click_mode", next}});
        mouse_listener_.configure(
            qs::parseMiddleMode(next),
            jsonInt(settings(), "middle_long_press_ms", 260),
            splitCommaList(jsonStr(settings(), "excluded_apps", "mstsc.exe")));
        return next;
    }

    Json buildPanelListItems(const qs::SelectionAnalysis& analysis, const std::string& group_filter) {
        Json rows = JArray{};
        if (analysis.direct_url) {
            rows.push(JObject{
                {"id", "url:direct"},
                {"title", t("直达网址：" + *analysis.direct_url, "Open URL: " + *analysis.direct_url)},
                {"subtitle", t("按 Enter 或点击直接用浏览器打开", "Open directly in browser")},
                {"icon", "ph:arrow-square-out"},
                {"badge", "URL"},
            });
        } else if (analysis.embedded_url) {
            rows.push(JObject{
                {"id", "url:embedded"},
                {"title", t("访问文中链接：" + *analysis.embedded_url, "Open link: " + *analysis.embedded_url)},
                {"subtitle", t("从选中文本中自动提取", "Extracted from selection")},
                {"icon", "ph:link"},
                {"badge", "URL"},
            });
        }

        std::vector<qs::SearchEngine> engines;
        {
            std::lock_guard<std::mutex> lk(store_mu_);
            engines = store_->filterByTag(analysis.tag);
            if (!analysis.tag && !group_filter.empty() && group_filter != "全部") {
                std::vector<qs::SearchEngine> by_group;
                for (const auto& e : engines) {
                    if (e.group == group_filter) by_group.push_back(e);
                }
                engines = std::move(by_group);
            }
            if (!analysis.tag && !engines.empty()) {
                auto def = store_->resolveDefault(jsonStr(settings(), "default_engine", "bing"));
                auto it = std::find_if(engines.begin(), engines.end(),
                                       [&](const qs::SearchEngine& e) { return e.id == def.id; });
                if (it != engines.end() && it != engines.begin()) {
                    qs::SearchEngine moved = *it;
                    engines.erase(it);
                    engines.insert(engines.begin(), std::move(moved));
                }
            }
        }

        std::string search_text = analysis.query_text.empty() ? analysis.cleaned_text : analysis.query_text;
        for (const auto& eng : engines) {
            std::string url = eng.renderUrl(search_text);
            std::string badge = eng.aliases.empty() ? eng.group : ("@" + eng.aliases.front());
            rows.push(JObject{
                {"id", "eng:" + eng.id},
                {"title", eng.name},
                {"subtitle", url},
                {"icon", eng.siteIcon()},
                {"badge", badge},
            });
        }
        return rows;
    }

    void openQuickPanel(const std::string& initial_text) {
        ensureStore();
        if (!hasHostUi()) {
            std::string prefill = initial_text.empty() ? "ks " : ("ks " + initial_text + " ");
            tool("show_launcher", JObject{{"text", prefill}});
            return;
        }

        panel_query_ = initial_text;
        panel_group_ = "全部";
        auto analysis = qs::analyzeSelection(initial_text);

        Json group_opts = JArray{JObject{{"value", "全部"}, {"title", "全部"}}};
        {
            std::lock_guard<std::mutex> lk(store_mu_);
            for (const auto& g : store_->groups()) {
                group_opts.push(JObject{{"value", g}, {"title", g}});
            }
        }

        Json body = JArray{
            JObject{
                {"type", "input"},
                {"id", "q"},
                {"label", t("关键词或网址（支持末尾 @引擎缩写，回车直搜）", "Keywords or URL (@alias, Enter to go)")},
                {"value", initial_text},
                {"placeholder", t("输入搜索词或粘贴网址，例如 python @gh", "Type query or URL, e.g. python @gh")},
                {"live", true},
                {"clearable", true},
            },
            JObject{
                {"type", "choice"},
                {"id", "group"},
                {"label", t("引擎分组", "Group")},
                {"value", panel_group_},
                {"options", group_opts},
            },
            JObject{
                {"type", "list"},
                {"id", "engines"},
                {"items", buildPanelListItems(analysis, panel_group_)},
                {"searchable", false},
            },
        };

        Json footer = JObject{
            {"actions", JArray{
                JObject{{"type", "button"}, {"id", "btn_go_default"}, {"text", t("默认引擎直搜", "Search Default")}, {"icon", "ph:magnifying-glass"}, {"variant", "primary"}},
                JObject{{"type", "button"}, {"id", "btn_open_group"}, {"text", t("当前组批量打开", "Open Group")}, {"icon", "ph:browsers"}},
                JObject{{"type", "button"}, {"id", "btn_manage"}, {"text", t("管理引擎", "Manage")}, {"icon", "ph:sliders-horizontal"}, {"variant", "subtle"}},
                JObject{{"type", "button"}, {"text", t("关闭", "Close")}, {"close", true}},
            }},
        };

        openUi(JObject{
            {"id", kPanelWinId},
            {"title", t("快搜 · 浏览器直达", "Quick Search")},
            {"subtitle", t("回车或点击即可用浏览器访问", "Press Enter or click to open")},
            {"body", body},
            {"footer", footer},
            {"width", 580},
            {"height", 480},
            {"minWidth", 440},
            {"minHeight", 360},
            {"closeOnEscape", true},
            {"focus", "q"},
        });
    }

    Json buildSettingsRows() {
        Json rows = JArray{};
        std::lock_guard<std::mutex> lk(store_mu_);
        for (const auto& eng : store_->all()) {
            std::string aliases;
            for (size_t i = 0; i < eng.aliases.size(); ++i) {
                if (i > 0) aliases += ", ";
                aliases += "@" + eng.aliases[i];
            }
            rows.push(JObject{
                {"id", eng.id},
                {"title", eng.name + "  (" + (aliases.empty() ? eng.id : aliases) + ")"},
                {"subtitle", "[" + eng.group + "] " + eng.url},
                {"icon", eng.siteIcon()},
                {"actions", JArray{JObject{{"id", "delete"}, {"title", t("删除", "Delete")}}}},
            });
        }
        return rows;
    }

    void openSettingsWindow() {
        ensureStore();
        if (!hasHostUi()) {
            notifyUser(t("当前 Win顺 版本不支持原生设置窗，请直接编辑数据目录中的 engines.json",
                         "Please edit engines.json in data folder"));
            return;
        }

        Json body = JArray{
            JObject{
                {"type", "section"},
                {"title", t("添加搜索引擎", "Add Search Engine")},
                {"children", JArray{
                    JObject{
                        {"type", "row"},
                        {"spacing", 8},
                        {"children", JArray{
                            JObject{{"type", "input"}, {"id", "new_name"}, {"label", t("名称", "Name")}, {"placeholder", "例如：小红书"}},
                            JObject{{"type", "input"}, {"id", "new_aliases"}, {"label", t("缩写别名", "Aliases")}, {"placeholder", "xhs, red"}},
                            JObject{{"type", "input"}, {"id", "new_group"}, {"label", t("分组", "Group")}, {"value", "自定义"}},
                        }},
                    },
                    JObject{
                        {"type", "input"},
                        {"id", "new_url"},
                        {"label", t("搜索网址模板（%s 代表搜索词）", "URL Template (%s = query)")},
                        {"placeholder", "https://www.xiaohongshu.com/search_result?keyword=%s"},
                    },
                    JObject{
                        {"type", "button"},
                        {"id", "btn_add_engine"},
                        {"text", t("添加到列表", "Add Engine")},
                        {"icon", "ph:plus"},
                        {"variant", "primary"},
                    },
                }},
            },
            JObject{
                {"type", "section"},
                {"title", t("已配置引擎", "Configured Engines")},
                {"children", JArray{
                    JObject{{"type", "list"}, {"id", "engine_list"}, {"items", buildSettingsRows()}, {"searchable", true}},
                }},
            },
        };

        Json footer = JObject{
            {"actions", JArray{
                JObject{{"type", "button"}, {"id", "btn_reset_engines"}, {"text", t("恢复默认引擎", "Reset Defaults")}, {"variant", "danger"}},
                JObject{{"type", "button"}, {"text", t("完成", "Done")}, {"close", true}},
            }},
        };

        openUi(JObject{
            {"id", kSettingsWinId},
            {"title", t("快搜 · 引擎管理", "Quick Search · Engines")},
            {"subtitle", t("数据保存在插件数据目录 engines.json", "Saved in data folder engines.json")},
            {"body", body},
            {"footer", footer},
            {"width", 640},
            {"height", 540},
            {"closeOnEscape", true},
        });
    }

    void handlePanelUiEvent(const Json& ev) {
        std::string ev_type = jsonStr(ev, "type");
        std::string ctrl_id = jsonStr(ev, "id");
        Json values = (ev.isObject() && ev.has("values")) ? ev["values"] : Json(JObject{});

        if (ev_type == "change" && (ctrl_id == "q" || ctrl_id == "group")) {
            panel_query_ = jsonStr(values, "q", panel_query_);
            panel_group_ = jsonStr(values, "group", panel_group_);
            auto analysis = qs::analyzeSelection(panel_query_);
            updateUi(JObject{
                {"id", kPanelWinId},
                {"patch", JObject{{"engines", JObject{{"items", buildPanelListItems(analysis, panel_group_)}}}}},
            });
            return;
        }

        if (ev_type == "submit" && ctrl_id == "q") {
            executePanelDefault(jsonStr(values, "q", panel_query_));
            return;
        }

        if (ev_type == "click") {
            if (ctrl_id == "btn_go_default") {
                executePanelDefault(jsonStr(values, "q", panel_query_));
            } else if (ctrl_id == "btn_open_group") {
                executePanelGroup(jsonStr(values, "q", panel_query_), jsonStr(values, "group", panel_group_));
            } else if (ctrl_id == "btn_manage") {
                openSettingsWindow();
            }
            return;
        }

        if ((ev_type == "activate" || ev_type == "select") && ctrl_id == "engines") {
            Json item = (ev.isObject() && ev.has("item")) ? ev["item"] : Json(JObject{});
            std::string row_id = jsonStr(item, "id");
            std::string url = resolvePanelRowUrl(row_id, jsonStr(values, "q", panel_query_));
            if (openBrowserUrl(url)) {
                closeUi(kPanelWinId);
            }
        }
    }

    std::string resolvePanelRowUrl(const std::string& row_id, const std::string& query_now) {
        auto analysis = qs::analyzeSelection(query_now);
        if (row_id == "url:direct") return analysis.direct_url.value_or("");
        if (row_id == "url:embedded") return analysis.embedded_url.value_or("");
        if (row_id.rfind("eng:", 0) == 0) {
            std::lock_guard<std::mutex> lk(store_mu_);
            if (auto eng = store_->findById(row_id.substr(4))) {
                return eng->renderUrl(analysis.query_text.empty() ? analysis.cleaned_text : analysis.query_text);
            }
        }
        return "";
    }

    void executePanelDefault(const std::string& query_now) {
        auto analysis = qs::analyzeSelection(query_now);
        if (analysis.direct_url) {
            if (openBrowserUrl(*analysis.direct_url)) {
                closeUi(kPanelWinId);
            }
            return;
        }
        std::string q = analysis.query_text.empty() ? analysis.cleaned_text : analysis.query_text;
        if (q.empty()) return;

        qs::SearchEngine eng;
        {
            std::lock_guard<std::mutex> lk(store_mu_);
            auto filtered = store_->filterByTag(analysis.tag);
            if (analysis.tag && !filtered.empty()) {
                eng = filtered.front();
            } else {
                eng = store_->resolveDefault(jsonStr(settings(), "default_engine", "bing"));
            }
        }
        if (openBrowserUrl(eng.renderUrl(q))) {
            closeUi(kPanelWinId);
        }
    }

    void executePanelGroup(const std::string& query_now, const std::string& group) {
        auto analysis = qs::analyzeSelection(query_now);
        std::string q = analysis.query_text.empty() ? analysis.cleaned_text : analysis.query_text;
        std::vector<qs::SearchEngine> batch;
        {
            std::lock_guard<std::mutex> lk(store_mu_);
            for (const auto& e : store_->activeEngines()) {
                if ((group.empty() || group == "全部" || e.group == group) && batch.size() < 6) {
                    batch.push_back(e);
                }
            }
        }
        for (const auto& eng : batch) {
            openBrowserUrl(eng.renderUrl(q));
        }
        closeUi(kPanelWinId);
    }

    void handleSettingsUiEvent(const Json& ev) {
        std::string ev_type = jsonStr(ev, "type");
        std::string ctrl_id = jsonStr(ev, "id");
        Json values = (ev.isObject() && ev.has("values")) ? ev["values"] : Json(JObject{});

        if (ev_type == "click" && ctrl_id == "btn_add_engine") {
            std::string err;
            {
                std::lock_guard<std::mutex> lk(store_mu_);
                err = store_->addEngine(
                    jsonStr(values, "new_name"),
                    jsonStr(values, "new_url"),
                    jsonStr(values, "new_aliases"),
                    jsonStr(values, "new_group", "自定义"));
            }
            if (err.empty()) {
                updateUi(JObject{
                    {"id", kSettingsWinId},
                    {"patch", JObject{{"engine_list", JObject{{"items", buildSettingsRows()}}}}},
                    {"notice", JObject{{"text", t("已添加搜索引擎", "Engine added")}, {"tone", "ok"}}},
                });
            } else {
                updateUi(JObject{
                    {"id", kSettingsWinId},
                    {"notice", JObject{{"text", err}, {"tone", "error"}}},
                });
            }
            return;
        }

        if (ev_type == "click" && ctrl_id == "btn_reset_engines") {
            {
                std::lock_guard<std::mutex> lk(store_mu_);
                store_->resetDefaults();
            }
            updateUi(JObject{
                {"id", kSettingsWinId},
                {"patch", JObject{{"engine_list", JObject{{"items", buildSettingsRows()}}}}},
                {"notice", JObject{{"text", t("已恢复默认引擎", "Defaults restored")}, {"tone", "ok"}}},
            });
            return;
        }

        if (ev_type == "itemAction" && ctrl_id == "engine_list" && jsonStr(ev, "action") == "delete") {
            Json item = (ev.isObject() && ev.has("item")) ? ev["item"] : Json(JObject{});
            bool deleted = false;
            {
                std::lock_guard<std::mutex> lk(store_mu_);
                deleted = store_->deleteEngine(jsonStr(item, "id"));
            }
            if (deleted) {
                updateUi(JObject{
                    {"id", kSettingsWinId},
                    {"patch", JObject{{"engine_list", JObject{{"items", buildSettingsRows()}}}}},
                    {"notice", JObject{{"text", t("已删除引擎", "Engine deleted")}, {"tone", "ok"}}},
                });
            }
        }
    }

    std::mutex store_mu_;
    std::unique_ptr<qs::EngineStore> store_;
    qs::MiddleClickListener mouse_listener_;

    std::atomic<bool> stopping_{false};
    std::atomic<bool> trigger_busy_{false};
    std::mutex worker_mu_;
    std::thread worker_thread_;

    std::string panel_query_;
    std::string panel_group_ = "全部";
};

}  // namespace

int main() {
    QuickSearchPlugin plugin;
    return plugin.serve();
}
