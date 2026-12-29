#include "engines.h"
#include "url_utils.h"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <sstream>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace qs {
namespace {

#ifdef _WIN32
std::wstring utf8ToWide(const std::string& s) {
    if (s.empty()) return L"";
    int len = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (len <= 0) return L"";
    std::wstring out(static_cast<size_t>(len), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), len);
    return out;
}

bool readFileUtf8(const std::string& path_utf8, std::string& out) {
    std::wstring wpath = utf8ToWide(path_utf8);
    HANDLE h = CreateFileW(
        wpath.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER sz{};
    if (!GetFileSizeEx(h, &sz) || sz.QuadPart < 0 || sz.QuadPart > 8 * 1024 * 1024) {
        CloseHandle(h);
        return false;
    }
    out.resize(static_cast<size_t>(sz.QuadPart));
    DWORD read_bytes = 0;
    bool ok = (sz.QuadPart == 0) ||
              (ReadFile(h, out.data(), static_cast<DWORD>(sz.QuadPart), &read_bytes, nullptr) != 0);
    CloseHandle(h);
    if (!ok) return false;
    out.resize(read_bytes);
    return true;
}

bool writeFileUtf8Atomic(const std::string& dir_utf8, const std::string& filename_utf8, const std::string& content) {
    std::wstring wdir = utf8ToWide(dir_utf8);
    if (!wdir.empty()) {
        std::error_code ec;
        std::filesystem::create_directories(std::filesystem::path(wdir), ec);
    }
    std::wstring wtarget = wdir.empty() ? utf8ToWide(filename_utf8) : (wdir + L"\\" + utf8ToWide(filename_utf8));
    std::wstring wtmp = wtarget + L".tmp";

    HANDLE h = CreateFileW(
        wtmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;

    DWORD written = 0;
    BOOL ok = content.empty() ? TRUE
                              : WriteFile(h, content.data(), static_cast<DWORD>(content.size()), &written, nullptr);
    CloseHandle(h);
    if (!ok || written != content.size()) {
        DeleteFileW(wtmp.c_str());
        return false;
    }
    if (!MoveFileExW(wtmp.c_str(), wtarget.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DeleteFileW(wtmp.c_str());
        return false;
    }
    return true;
}
#else
bool readFileUtf8(const std::string& path_utf8, std::string& out) {
    std::ifstream ifs(path_utf8, std::ios::binary);
    if (!ifs) return false;
    std::ostringstream ss;
    ss << ifs.rdbuf();
    out = ss.str();
    return true;
}

bool writeFileUtf8Atomic(const std::string& dir_utf8, const std::string& filename_utf8, const std::string& content) {
    std::error_code ec;
    if (!dir_utf8.empty()) std::filesystem::create_directories(dir_utf8, ec);
    std::filesystem::path target = dir_utf8.empty() ? std::filesystem::path(filename_utf8)
                                                    : (std::filesystem::path(dir_utf8) / filename_utf8);
    std::filesystem::path tmp = target;
    tmp += ".tmp";
    {
        std::ofstream ofs(tmp, std::ios::binary | std::ios::trunc);
        if (!ofs) return false;
        ofs.write(content.data(), static_cast<std::streamsize>(content.size()));
        if (!ofs) return false;
    }
    std::filesystem::rename(tmp, target, ec);
    return !ec;
}
#endif

std::string jsonEscape(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (unsigned char c : s) {
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20) {
                    char buf[8];
                    std::snprintf(buf, sizeof(buf), "\\u%04x", c);
                    out += buf;
                } else {
                    out.push_back(static_cast<char>(c));
                }
        }
    }
    return out;
}

std::string serializeEnginesJson(const std::vector<SearchEngine>& list) {
    std::string out = "[\n";
    for (size_t i = 0; i < list.size(); ++i) {
        const auto& e = list[i];
        out += "  {\n";
        out += "    \"id\": \"" + jsonEscape(e.id) + "\",\n";
        out += "    \"name\": \"" + jsonEscape(e.name) + "\",\n";
        out += "    \"aliases\": [";
        for (size_t j = 0; j < e.aliases.size(); ++j) {
            if (j > 0) out += ", ";
            out += "\"" + jsonEscape(e.aliases[j]) + "\"";
        }
        out += "],\n";
        out += "    \"group\": \"" + jsonEscape(e.group) + "\",\n";
        out += "    \"url\": \"" + jsonEscape(e.url) + "\",\n";
        out += "    \"home\": \"" + jsonEscape(e.home) + "\",\n";
        out += std::string("    \"enabled\": ") + (e.enabled ? "true" : "false") + "\n";
        out += (i + 1 < list.size()) ? "  },\n" : "  }\n";
    }
    out += "]\n";
    return out;
}

// Minimal, strict JSON reader for engines.json array of objects.
struct JsonCursor {
    const std::string& src;
    size_t pos = 0;

    void skipWs() {
        while (pos < src.size() &&
               (src[pos] == ' ' || src[pos] == '\t' || src[pos] == '\r' || src[pos] == '\n')) {
            ++pos;
        }
    }
    bool consume(char ch) {
        skipWs();
        if (pos < src.size() && src[pos] == ch) {
            ++pos;
            return true;
        }
        return false;
    }
    bool parseString(std::string& out) {
        skipWs();
        if (pos >= src.size() || src[pos] != '"') return false;
        ++pos;
        out.clear();
        while (pos < src.size()) {
            char c = src[pos++];
            if (c == '"') return true;
            if (c == '\\') {
                if (pos >= src.size()) return false;
                char esc = src[pos++];
                switch (esc) {
                    case '"': out.push_back('"'); break;
                    case '\\': out.push_back('\\'); break;
                    case '/': out.push_back('/'); break;
                    case 'b': out.push_back('\b'); break;
                    case 'f': out.push_back('\f'); break;
                    case 'n': out.push_back('\n'); break;
                    case 'r': out.push_back('\r'); break;
                    case 't': out.push_back('\t'); break;
                    default: out.push_back(esc); break;
                }
            } else {
                out.push_back(c);
            }
        }
        return false;
    }
    bool parseBool(bool& out) {
        skipWs();
        if (src.compare(pos, 4, "true") == 0) {
            pos += 4;
            out = true;
            return true;
        }
        if (src.compare(pos, 5, "false") == 0) {
            pos += 5;
            out = false;
            return true;
        }
        return false;
    }
    bool parseStringArray(std::vector<std::string>& out) {
        if (!consume('[')) return false;
        out.clear();
        if (consume(']')) return true;
        while (pos < src.size()) {
            std::string item;
            if (!parseString(item)) return false;
            item = toLowerAscii(cleanText(item));
            if (!item.empty()) out.push_back(std::move(item));
            if (consume(']')) return true;
            if (!consume(',')) return false;
        }
        return false;
    }
    bool skipValue() {
        skipWs();
        if (pos >= src.size()) return false;
        char c = src[pos];
        if (c == '"') {
            std::string dummy;
            return parseString(dummy);
        }
        if (c == '[') {
            ++pos;
            if (consume(']')) return true;
            while (pos < src.size()) {
                if (!skipValue()) return false;
                if (consume(']')) return true;
                if (!consume(',')) return false;
            }
            return false;
        }
        if (c == '{') {
            ++pos;
            if (consume('}')) return true;
            while (pos < src.size()) {
                std::string k;
                if (!parseString(k) || !consume(':') || !skipValue()) return false;
                if (consume('}')) return true;
                if (!consume(',')) return false;
            }
            return false;
        }
        while (pos < src.size() && src[pos] != ',' && src[pos] != '}' && src[pos] != ']') ++pos;
        return true;
    }
};

bool isHttpUrl(const std::string& url) {
    std::string l = toLowerAscii(url);
    return l.rfind("http://", 0) == 0 || l.rfind("https://", 0) == 0;
}

bool parseEnginesJson(const std::string& text, std::vector<SearchEngine>& out) {
    JsonCursor cur{text, 0};
    if (!cur.consume('[')) return false;
    out.clear();
    if (cur.consume(']')) return true;
    while (cur.pos < cur.src.size()) {
        if (!cur.consume('{')) return false;
        SearchEngine e;
        if (!cur.consume('}')) {
            while (cur.pos < cur.src.size()) {
                std::string key;
                if (!cur.parseString(key) || !cur.consume(':')) return false;
                if (key == "id") {
                    if (!cur.parseString(e.id)) return false;
                } else if (key == "name") {
                    if (!cur.parseString(e.name)) return false;
                } else if (key == "group") {
                    if (!cur.parseString(e.group)) return false;
                } else if (key == "url") {
                    if (!cur.parseString(e.url)) return false;
                } else if (key == "home") {
                    if (!cur.parseString(e.home)) return false;
                } else if (key == "aliases") {
                    if (!cur.parseStringArray(e.aliases)) return false;
                } else if (key == "enabled") {
                    if (!cur.parseBool(e.enabled)) return false;
                } else {
                    if (!cur.skipValue()) return false;
                }
                if (cur.consume('}')) break;
                if (!cur.consume(',')) return false;
            }
        }
        if (!e.id.empty() && !e.name.empty() && isHttpUrl(e.url)) {
            if (e.group.empty()) e.group = "搜索";
            out.push_back(std::move(e));
        }
        if (cur.consume(']')) return true;
        if (!cur.consume(',')) return false;
    }
    return false;
}

}  // namespace

bool SearchEngine::matchesTag(const std::string& tag) const {
    std::string t = toLowerAscii(tag);
    if (t == toLowerAscii(id) || t == toLowerAscii(name) || t == toLowerAscii(group)) {
        return true;
    }
    for (const auto& a : aliases) {
        if (toLowerAscii(a) == t) return true;
    }
    return false;
}

std::string SearchEngine::renderUrl(const std::string& query) const {
    return buildSearchUrl(url, query, home);
}

std::string SearchEngine::siteIcon() const {
    const std::string& target = home.empty() ? url : home;
    size_t scheme = target.find("://");
    if (scheme != std::string::npos) {
        size_t slash = target.find('/', scheme + 3);
        return "site:" + (slash == std::string::npos ? target : target.substr(0, slash));
    }
    return "ph:globe";
}

std::vector<SearchEngine> defaultEngines() {
    return {
        {"bing", "必应 Bing", {"b", "bing", "by"}, "搜索", "https://www.bing.com/search?q=%s", "https://www.bing.com/", true},
        {"google", "Google", {"g", "gg", "google"}, "搜索", "https://www.google.com/search?q=%s", "https://www.google.com/", true},
        {"baidu", "百度", {"bd", "baidu"}, "搜索", "https://www.baidu.com/s?wd=%s", "https://www.baidu.com/", true},
        {"duckduckgo", "DuckDuckGo", {"ddg", "duck"}, "搜索", "https://duckduckgo.com/?q=%s", "https://duckduckgo.com/", true},
        {"github", "GitHub", {"gh", "git"}, "开发", "https://github.com/search?q=%s", "https://github.com/", true},
        {"zhihu", "知乎", {"zh", "zhihu"}, "社区", "https://www.zhihu.com/search?type=content&q=%s", "https://www.zhihu.com/", true},
        {"bilibili", "哔哩哔哩", {"bili", "bl", "bz"}, "视频", "https://search.bilibili.com/all?keyword=%s", "https://www.bilibili.com/", true},
        {"youtube", "YouTube", {"yt", "ytb"}, "视频", "https://www.youtube.com/results?search_query=%s", "https://www.youtube.com/", true},
        {"douban", "豆瓣", {"db", "douban"}, "社区", "https://www.douban.com/search?q=%s", "https://www.douban.com/", true},
        {"wiki", "维基百科", {"wk", "wiki"}, "百科", "https://zh.wikipedia.org/w/index.php?search=%s", "https://zh.wikipedia.org/", true},
        {"deepl", "DeepL 翻译", {"tr", "dl", "deepl"}, "翻译", "https://www.deepl.com/translator#auto/zh/%s", "https://www.deepl.com/translator", true},
        {"jd", "京东", {"jd"}, "购物", "https://search.jd.com/Search?keyword=%s", "https://www.jd.com/", true},
        {"taobao", "淘宝", {"tb"}, "购物", "https://s.taobao.com/search?q=%s", "https://www.taobao.com/", true},
    };
}

EngineStore::EngineStore(std::string data_dir_utf8)
    : data_dir_utf8_(std::move(data_dir_utf8)) {
    load();
}

void EngineStore::load() {
    std::string path = data_dir_utf8_.empty() ? "engines.json" : (data_dir_utf8_ + "/engines.json");
    std::string raw;
    std::vector<SearchEngine> parsed;
    if (readFileUtf8(path, raw) && parseEnginesJson(raw, parsed) && !parsed.empty()) {
        engines_ = std::move(parsed);
        return;
    }
    engines_ = defaultEngines();
    save();
}

void EngineStore::save() const {
    writeFileUtf8Atomic(data_dir_utf8_, "engines.json", serializeEnginesJson(engines_));
}

void EngineStore::resetDefaults() {
    engines_ = defaultEngines();
    save();
}

std::vector<SearchEngine> EngineStore::activeEngines() const {
    std::vector<SearchEngine> res;
    for (const auto& e : engines_) {
        if (e.enabled) res.push_back(e);
    }
    return res;
}

std::optional<SearchEngine> EngineStore::findById(const std::string& id) const {
    for (const auto& e : engines_) {
        if (e.id == id) return e;
    }
    return std::nullopt;
}

SearchEngine EngineStore::resolveDefault(const std::string& preferred_id) const {
    auto active = activeEngines();
    const auto& pool = active.empty() ? engines_ : active;
    if (!preferred_id.empty() && preferred_id != "first") {
        for (const auto& e : pool) {
            if (e.id == preferred_id) return e;
        }
    }
    return pool.front();
}

std::vector<std::string> EngineStore::groups() const {
    std::vector<std::string> out;
    for (const auto& e : activeEngines()) {
        if (std::find(out.begin(), out.end(), e.group) == out.end()) {
            out.push_back(e.group);
        }
    }
    return out;
}

std::vector<SearchEngine> EngineStore::filterByTag(const std::optional<std::string>& tag) const {
    auto active = activeEngines();
    if (!tag || tag->empty()) return active;
    std::vector<SearchEngine> matched;
    for (const auto& e : active) {
        if (e.matchesTag(*tag)) matched.push_back(e);
    }
    return matched.empty() ? active : matched;
}

std::string EngineStore::addEngine(
    const std::string& name,
    const std::string& url,
    const std::string& aliases_text,
    const std::string& group,
    const std::string& home) {
    std::string clean_name = cleanText(name);
    std::string clean_url = cleanText(url);
    if (clean_name.empty()) return "引擎名称不能为空";
    if (!isHttpUrl(clean_url)) return "搜索网址必须以 http:// 或 https:// 开头";

    std::string slug;
    for (char c : toLowerAscii(clean_name)) {
        if (std::isalnum(static_cast<unsigned char>(c)) || c == '_' || c == '-') slug.push_back(c);
    }
    if (slug.empty()) slug = "custom" + std::to_string(engines_.size() + 1);
    std::string eid = slug;
    int idx = 2;
    while (findById(eid).has_value()) {
        eid = slug + "_" + std::to_string(idx++);
    }

    std::vector<std::string> aliases;
    std::string cur;
    for (size_t i = 0; i <= aliases_text.size(); ++i) {
        bool sep = (i == aliases_text.size() || aliases_text[i] == ',' || aliases_text[i] == ' ' ||
                    aliases_text[i] == '\t');
        if (!sep && i + 2 < aliases_text.size() && aliases_text.compare(i, 3, "，") == 0) {
            sep = true;
            i += 2;
        }
        if (sep) {
            std::string tok = toLowerAscii(cleanText(cur));
            if (!tok.empty()) aliases.push_back(std::move(tok));
            cur.clear();
        } else {
            cur.push_back(aliases_text[i]);
        }
    }

    SearchEngine eng;
    eng.id = std::move(eid);
    eng.name = std::move(clean_name);
    eng.aliases = std::move(aliases);
    eng.group = cleanText(group);
    if (eng.group.empty()) eng.group = "自定义";
    eng.url = std::move(clean_url);
    eng.home = cleanText(home);
    eng.enabled = true;

    engines_.push_back(std::move(eng));
    save();
    return "";
}

bool EngineStore::deleteEngine(const std::string& id) {
    auto it = std::remove_if(engines_.begin(), engines_.end(), [&](const SearchEngine& e) {
        return e.id == id;
    });
    if (it == engines_.end()) return false;
    engines_.erase(it, engines_.end());
    if (engines_.empty()) {
        resetDefaults();
    } else {
        save();
    }
    return true;
}

}  // namespace qs
