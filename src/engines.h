#pragma once

#include <optional>
#include <string>
#include <vector>

namespace qs {

struct SearchEngine {
    std::string id;
    std::string name;
    std::vector<std::string> aliases;
    std::string group;
    std::string url;
    std::string home;
    bool enabled = true;

    bool matchesTag(const std::string& tag) const;
    std::string renderUrl(const std::string& query) const;
    std::string siteIcon() const;
};

class EngineStore {
public:
    explicit EngineStore(std::string data_dir_utf8);

    void load();
    void save() const;
    void resetDefaults();

    const std::vector<SearchEngine>& all() const { return engines_; }
    std::vector<SearchEngine> activeEngines() const;
    std::optional<SearchEngine> findById(const std::string& id) const;
    SearchEngine resolveDefault(const std::string& preferred_id) const;
    std::vector<std::string> groups() const;
    std::vector<SearchEngine> filterByTag(const std::optional<std::string>& tag) const;

    // Returns empty string on success, or error message on validation failure.
    std::string addEngine(
        const std::string& name,
        const std::string& url,
        const std::string& aliases_text,
        const std::string& group,
        const std::string& home = "");

    bool deleteEngine(const std::string& id);

private:
    std::string data_dir_utf8_;
    std::vector<SearchEngine> engines_;
};

std::vector<SearchEngine> defaultEngines();

}  // namespace qs
