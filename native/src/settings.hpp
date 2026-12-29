#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <utility>
#include <vector>

#include "nlohmann/json.hpp"

namespace vibezoo::settings {

using json = nlohmann::json;

struct WebEngine {
    std::string name;
    std::string type;
    std::string method;
    std::string url;
    std::vector<std::pair<std::string, std::string>> headers;
    json body = json::object();
    std::string result_selector;
    std::string title_selector;
    std::string link_selector;
    std::string snippet_selector;
    std::string results_path;
    std::string title_path;
    std::string link_path;
    std::string snippet_path;
};

struct WebSettings {
    std::vector<WebEngine> engines;
    std::vector<std::string> search_order;
    bool fallback_on_empty = true;
    std::int64_t max_redirects = 5;
    std::int64_t timeout_ms = 15000;
    std::string accept_language = "en-US,en;q=0.9";
};

struct AuditSettings {
    std::vector<std::string> secret_patterns;
    double entropy_threshold = 4.5;
    std::size_t oversized_function_lines = 80;
    std::size_t god_class_methods = 15;
    bool allow_linter = false;
    std::size_t complexity_warn = 10;
    std::size_t complexity_high = 15;
    std::size_t max_nesting_depth = 4;
    std::size_t complexity_spike_delta = 2;
};

struct CodeGraphSettings {
    std::vector<std::string> exclude;
    std::uint64_t max_file_bytes = 1024 * 1024;
};

struct InspectSettings {
    std::string ocr_lang_default = "auto";
    std::string tesseract_path;
    std::string pdftotext_path;
};

struct RefactorSettings {
    double fuzzy_threshold = 0.85;
    std::int64_t backup_keep_days = 14;
};

struct Settings {
    WebSettings web;
    AuditSettings audit;
    CodeGraphSettings code_graph;
    InspectSettings inspect;
    RefactorSettings refactor;
};

Settings default_settings();
Settings load_from_file(const std::filesystem::path& path);
const Settings& load();
const Settings& instance();

json default_config_json();

struct ValidationResult {
    bool valid = true;
    bool exists = true;
    std::vector<std::string> errors;
    std::vector<std::string> warnings;
};

ValidationResult validate_file(const std::filesystem::path& path);
ValidationResult validate_document(const json& document);

}  // namespace vibezoo::settings
