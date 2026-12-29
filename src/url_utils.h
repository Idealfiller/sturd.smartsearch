#pragma once

#include <optional>
#include <string>
#include <utility>

namespace qs {

struct SelectionAnalysis {
    std::string raw_text;
    std::string cleaned_text;
    std::optional<std::string> direct_url;
    std::optional<std::string> embedded_url;
    std::optional<std::string> tag;
    std::string query_text;
};

std::string toLowerAscii(std::string s);
std::string cleanText(const std::string& input);
std::string urlEncodeUtf8(const std::string& input);
std::optional<std::string> normalizeDirectUrl(const std::string& input);
std::optional<std::string> extractEmbeddedUrl(const std::string& input);
std::pair<std::string, std::optional<std::string>> parseQueryAndTag(const std::string& input);
SelectionAnalysis analyzeSelection(const std::string& input);
std::string buildSearchUrl(const std::string& tmpl, const std::string& query, const std::string& home = "");

}  // namespace qs
