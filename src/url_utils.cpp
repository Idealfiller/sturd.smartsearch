#include "url_utils.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <unordered_set>
#include <vector>

namespace qs {
namespace {

bool startsWithIgnoreCase(const std::string& s, const std::string& prefix) {
    if (s.size() < prefix.size()) return false;
    for (size_t i = 0; i < prefix.size(); ++i) {
        if (std::tolower(static_cast<unsigned char>(s[i])) !=
            std::tolower(static_cast<unsigned char>(prefix[i]))) {
            return false;
        }
    }
    return true;
}

std::string stripInvisibleUtf8(const std::string& input) {
    std::string out;
    out.reserve(input.size());
    for (size_t i = 0; i < input.size();) {
        unsigned char c = static_cast<unsigned char>(input[i]);
        // UTF-8 BOM EF BB BF
        if (c == 0xEF && i + 2 < input.size() &&
            static_cast<unsigned char>(input[i + 1]) == 0xBB &&
            static_cast<unsigned char>(input[i + 2]) == 0xBF) {
            i += 3;
            continue;
        }
        // U+200B..U+200F (E2 80 8B..8F) and U+202A..U+202E (E2 80 AA..AE)
        if (c == 0xE2 && i + 2 < input.size() &&
            static_cast<unsigned char>(input[i + 1]) == 0x80) {
            unsigned char b2 = static_cast<unsigned char>(input[i + 2]);
            if ((b2 >= 0x8B && b2 <= 0x8F) || (b2 >= 0xAA && b2 <= 0xAE)) {
                i += 3;
                continue;
            }
        }
        out.push_back(input[i]);
        ++i;
    }
    return out;
}

bool isAsciiWrapChar(char c) {
    switch (c) {
        case ' ': case '\t': case '\r': case '\n':
        case '\'': case '"': case '`': case '<': case '>':
        case '(': case ')': case '[': case ']': case '{': case '}':
        case '.': case ',': case ';': case ':': case '!': case '?':
            return true;
        default:
            return false;
    }
}

std::string stripOuterWrappers(std::string s) {
    static const std::vector<std::string> kZhWraps = {
        "（", "）", "【", "】", "《", "》", "「", "」", "『", "』",
        "，", "。", "；", "：", "！", "？", "、"
    };
    bool changed = true;
    while (changed && !s.empty()) {
        changed = false;
        while (!s.empty() && isAsciiWrapChar(s.front())) {
            s.erase(s.begin());
            changed = true;
        }
        while (!s.empty() && isAsciiWrapChar(s.back())) {
            s.pop_back();
            changed = true;
        }
        for (const auto& w : kZhWraps) {
            if (s.size() >= w.size() && s.compare(0, w.size(), w) == 0) {
                s.erase(0, w.size());
                changed = true;
            }
            if (s.size() >= w.size() && s.compare(s.size() - w.size(), w.size(), w) == 0) {
                s.erase(s.size() - w.size());
                changed = true;
            }
        }
    }
    return s;
}

bool isValidPort(const std::string& port) {
    if (port.empty() || port.size() > 5) return false;
    int val = 0;
    for (char c : port) {
        if (!std::isdigit(static_cast<unsigned char>(c))) return false;
        val = val * 10 + (c - '0');
    }
    return val >= 1 && val <= 65535;
}

bool isValidIpv4(const std::string& host) {
    int dots = 0;
    size_t start = 0;
    for (size_t i = 0; i <= host.size(); ++i) {
        if (i == host.size() || host[i] == '.') {
            if (i == start || i - start > 3) return false;
            int val = 0;
            for (size_t j = start; j < i; ++j) {
                if (!std::isdigit(static_cast<unsigned char>(host[j]))) return false;
                val = val * 10 + (host[j] - '0');
            }
            if (val < 0 || val > 255) return false;
            if (i < host.size()) ++dots;
            start = i + 1;
        }
    }
    return dots == 3;
}

bool isValidDomain(const std::string& host) {
    if (host.empty() || host.size() > 253) return false;
    size_t dot = host.rfind('.');
    if (dot == std::string::npos || dot == 0 || dot + 1 >= host.size()) return false;

    // Validate TLD: 2..24 ASCII letters
    std::string tld = toLowerAscii(host.substr(dot + 1));
    if (tld.size() < 2 || tld.size() > 24) return false;
    for (char c : tld) {
        if (c < 'a' || c > 'z') return false;
    }

    // Validate labels
    size_t start = 0;
    while (start <= host.size()) {
        size_t next = host.find('.', start);
        if (next == std::string::npos) next = host.size();
        size_t len = next - start;
        if (len == 0 || len > 63) return false;
        if (host[start] == '-' || host[next - 1] == '-') return false;
        for (size_t i = start; i < next; ++i) {
            unsigned char c = static_cast<unsigned char>(host[i]);
            if (!std::isalnum(c) && c != '-') return false;
        }
        if (next == host.size()) break;
        start = next + 1;
    }
    return true;
}

bool isNonDomainExtension(const std::string& ext) {
    static const std::unordered_set<std::string> kExts = {
        "py", "js", "ts", "tsx", "jsx", "json", "md", "txt", "log", "ini", "cfg",
        "yaml", "yml", "toml", "xml", "html", "htm", "css", "scss", "cpp", "hpp",
        "c", "h", "cs", "java", "go", "rs", "rb", "php", "sh", "ps1", "bat", "cmd",
        "exe", "dll", "msi", "zip", "rar", "7z", "tar", "gz", "pdf", "doc", "docx",
        "xls", "xlsx", "ppt", "pptx", "png", "jpg", "jpeg", "gif", "webp", "svg",
        "mp3", "mp4", "mkv", "avi", "wav", "flac", "csv", "sql", "db", "sqlite"
    };
    return kExts.count(ext) > 0;
}

}  // namespace

std::string toLowerAscii(std::string s) {
    for (char& c : s) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    return s;
}

std::string cleanText(const std::string& input) {
    std::string stripped = stripInvisibleUtf8(input);
    std::string out;
    out.reserve(stripped.size());
    bool in_space = false;
    for (char ch : stripped) {
        if (ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n') {
            if (!out.empty() && !in_space) {
                out.push_back(' ');
                in_space = true;
            }
        } else {
            out.push_back(ch);
            in_space = false;
        }
    }
    while (!out.empty() && out.back() == ' ') out.pop_back();
    return out;
}

std::string urlEncodeUtf8(const std::string& input) {
    static const char kHex[] = "0123456789ABCDEF";
    std::string out;
    out.reserve(input.size() * 2);
    for (unsigned char c : input) {
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
            (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '~') {
            out.push_back(static_cast<char>(c));
        } else if (c == ' ') {
            out.push_back('+');
        } else {
            out.push_back('%');
            out.push_back(kHex[c >> 4]);
            out.push_back(kHex[c & 0x0F]);
        }
    }
    return out;
}

std::optional<std::string> normalizeDirectUrl(const std::string& input) {
    if (input.empty()) return std::nullopt;
    std::string cand = stripOuterWrappers(stripInvisibleUtf8(input));
    if (cand.empty()) return std::nullopt;

    for (char c : cand) {
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '<' || c == '>' || c == '"') {
            return std::nullopt;
        }
    }

    // Explicit safe schemes
    if (startsWithIgnoreCase(cand, "http://") || startsWithIgnoreCase(cand, "https://")) {
        size_t pos = cand.find("://");
        if (pos != std::string::npos && pos + 3 < cand.size()) return cand;
        return std::nullopt;
    }
    if (startsWithIgnoreCase(cand, "mailto:") && cand.find('@') != std::string::npos) {
        return cand;
    }

    // Reject dangerous schemes
    if (startsWithIgnoreCase(cand, "javascript:") ||
        startsWithIgnoreCase(cand, "data:") ||
        startsWithIgnoreCase(cand, "vbscript:") ||
        startsWithIgnoreCase(cand, "file:")) {
        return std::nullopt;
    }

    // Bare host[:port][/path]
    size_t slash = cand.find('/');
    std::string host_port = (slash == std::string::npos) ? cand : cand.substr(0, slash);
    size_t colon = host_port.find(':');
    std::string host = (colon == std::string::npos) ? host_port : host_port.substr(0, colon);
    if (colon != std::string::npos) {
        if (!isValidPort(host_port.substr(colon + 1))) return std::nullopt;
    }

    std::string lower_host = toLowerAscii(host);
    if (lower_host == "localhost") {
        return "http://" + cand;
    }
    if (isValidIpv4(lower_host)) {
        return "http://" + cand;
    }
    if (isValidDomain(lower_host)) {
        size_t dot = lower_host.rfind('.');
        std::string tld = lower_host.substr(dot + 1);
        if (slash == std::string::npos && colon == std::string::npos && isNonDomainExtension(tld)) {
            return std::nullopt;
        }
        return "https://" + cand;
    }
    return std::nullopt;
}

std::optional<std::string> extractEmbeddedUrl(const std::string& input) {
    if (input.empty()) return std::nullopt;
    std::string lower = toLowerAscii(input);
    size_t pos = lower.find("https://");
    size_t pos_http = lower.find("http://");
    if (pos == std::string::npos || (pos_http != std::string::npos && pos_http < pos)) {
        pos = pos_http;
    }
    if (pos == std::string::npos) return std::nullopt;

    size_t end = pos;
    while (end < input.size()) {
        unsigned char c = static_cast<unsigned char>(input[end]);
        if (c <= 0x20 || c == '<' || c == '>' || c == '"' || c == '\'') break;
        // Stop on common CJK punctuation (UTF-8 3-byte sequences starting with EF BC or E3 80)
        if ((c == 0xEF && end + 2 < input.size() && static_cast<unsigned char>(input[end + 1]) == 0xBC) ||
            (c == 0xE3 && end + 2 < input.size() && static_cast<unsigned char>(input[end + 1]) == 0x80)) {
            break;
        }
        ++end;
    }
    std::string url = input.substr(pos, end - pos);
    while (!url.empty() && (url.back() == '.' || url.back() == ',' || url.back() == ';' ||
                            url.back() == ':' || url.back() == '!' || url.back() == '?' ||
                            url.back() == ')' || url.back() == ']' || url.back() == '}')) {
        url.pop_back();
    }
    if (url.size() <= 8) return std::nullopt;
    return url;
}

std::pair<std::string, std::optional<std::string>> parseQueryAndTag(const std::string& input) {
    std::string cleaned = cleanText(input);
    if (cleaned.empty()) return {"", std::nullopt};

    size_t sp = cleaned.rfind(" @");
    if (sp != std::string::npos && sp + 2 < cleaned.size()) {
        std::string tag = cleaned.substr(sp + 2);
        if (tag.find(' ') == std::string::npos && tag.find('@') == std::string::npos) {
            std::string body = cleaned.substr(0, sp);
            while (!body.empty() && body.back() == ' ') body.pop_back();
            return {body, toLowerAscii(tag)};
        }
    }
    return {cleaned, std::nullopt};
}

SelectionAnalysis analyzeSelection(const std::string& input) {
    SelectionAnalysis res;
    res.raw_text = input;
    res.cleaned_text = cleanText(input);
    if (res.cleaned_text.empty()) return res;

    if (auto url = normalizeDirectUrl(res.cleaned_text)) {
        res.direct_url = *url;
        res.query_text = res.cleaned_text;
        return res;
    }

    auto [body, tag] = parseQueryAndTag(res.cleaned_text);
    res.query_text = std::move(body);
    res.tag = std::move(tag);
    res.embedded_url = extractEmbeddedUrl(res.query_text);
    return res;
}

std::string buildSearchUrl(const std::string& tmpl, const std::string& query, const std::string& home) {
    std::string q = cleanText(query);
    if (q.empty()) {
        if (!home.empty()) return home;
        std::string out = tmpl;
        for (const char* ph : {"%s", "%raw%"}) {
            size_t p = 0;
            while ((p = out.find(ph, p)) != std::string::npos) out.erase(p, std::char_traits<char>::length(ph));
        }
        return out;
    }
    std::string encoded = urlEncodeUtf8(q);
    std::string out = tmpl;
    bool replaced = false;
    for (size_t p = 0; (p = out.find("%s", p)) != std::string::npos;) {
        out.replace(p, 2, encoded);
        p += encoded.size();
        replaced = true;
    }
    for (size_t p = 0; (p = out.find("%raw%", p)) != std::string::npos;) {
        out.replace(p, 5, q);
        p += q.size();
        replaced = true;
    }
    return replaced ? out : (out + encoded);
}

}  // namespace qs
