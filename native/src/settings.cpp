#include "settings.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <limits>
#include <mutex>
#include <optional>
#include <regex>
#include <set>
#include <string_view>
#include <system_error>

#include "platform/platform.hpp"

namespace vibezoo::settings {
namespace {

std::string lower(std::string text) {
    std::transform(text.begin(), text.end(), text.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return text;
}

bool iequal_ascii(std::string_view left, std::string_view right) {
    if (left.size() != right.size()) return false;
    for (std::size_t i = 0; i < left.size(); ++i) {
        if (std::tolower(static_cast<unsigned char>(left[i])) !=
            std::tolower(static_cast<unsigned char>(right[i]))) {
            return false;
        }
    }
    return true;
}

std::string upper(std::string text) {
    std::transform(text.begin(), text.end(), text.begin(),
                   [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
    return text;
}

std::string regex_pattern(std::string pattern) {
    if (pattern.starts_with("(?i)")) pattern.erase(0, 4);
    return pattern;
}

bool is_http_url(std::string_view url) {
    const std::string folded = lower(std::string(url));
    return folded.rfind("http://", 0) == 0 || folded.rfind("https://", 0) == 0;
}

bool valid_dot_path(std::string_view path) {
    if (path.empty()) return false;
    std::size_t start = 0;
    while (start <= path.size()) {
        const std::size_t end = path.find('.', start);
        const std::string_view part = path.substr(start, end == std::string_view::npos
                                                         ? path.size() - start
                                                         : end - start);
        if (part.empty()) return false;
        if (end == std::string_view::npos) break;
        start = end + 1;
    }
    return true;
}

std::optional<std::string> string_value(const json& object, const char* key) {
    if (!object.is_object()) return std::nullopt;
    const auto it = object.find(key);
    if (it == object.end() || !it->is_string()) return std::nullopt;
    return it->get<std::string>();
}

std::optional<bool> bool_value(const json& object, const char* key) {
    if (!object.is_object()) return std::nullopt;
    const auto it = object.find(key);
    if (it == object.end() || !it->is_boolean()) return std::nullopt;
    return it->get<bool>();
}

std::optional<double> number_value(const json& object, const char* key) {
    if (!object.is_object()) return std::nullopt;
    const auto it = object.find(key);
    if (it == object.end() || !it->is_number()) return std::nullopt;
    const double value = it->get<double>();
    if (!std::isfinite(value)) return std::nullopt;
    return value;
}

std::optional<std::int64_t> integer_value(const json& object, const char* key) {
    if (!object.is_object()) return std::nullopt;
    const auto it = object.find(key);
    if (it == object.end() || !it->is_number_integer()) return std::nullopt;
    return it->get<std::int64_t>();
}

std::vector<std::string> string_array(const json& value) {
    std::vector<std::string> out;
    if (!value.is_array()) return out;
    for (const auto& item : value) {
        if (item.is_string()) out.push_back(item.get<std::string>());
    }
    return out;
}

std::vector<std::pair<std::string, std::string>> header_object(const json& value) {
    std::vector<std::pair<std::string, std::string>> out;
    if (!value.is_object()) return out;
    for (auto it = value.begin(); it != value.end(); ++it) {
        if (it.value().is_string()) out.emplace_back(it.key(), it.value().get<std::string>());
    }
    return out;
}

WebEngine generic_engine(std::string name) {
    WebEngine engine;
    engine.name = std::move(name);
    engine.type = "html_scrape";
    engine.method = "GET";
    return engine;
}

void apply_engine(WebEngine& engine, const json& value) {
    if (!value.is_object()) return;
    if (const auto type = string_value(value, "type"); type && !type->empty()) {
        engine.type = *type;
    }
    if (const auto method = string_value(value, "method"); method && !method->empty()) {
        engine.method = upper(*method);
    }
    if (const auto url = string_value(value, "url")) engine.url = *url;
    if (const auto headers = value.find("headers");
        headers != value.end() && headers->is_object()) {
        engine.headers = header_object(*headers);
    }
    if (const auto body = value.find("body"); body != value.end() && body->is_object()) {
        engine.body = *body;
    }
    if (const auto selector = string_value(value, "result_selector")) {
        engine.result_selector = *selector;
    }
    if (const auto selector = string_value(value, "title_selector")) {
        engine.title_selector = *selector;
    }
    if (const auto selector = string_value(value, "link_selector")) {
        engine.link_selector = *selector;
    }
    if (const auto selector = string_value(value, "snippet_selector")) {
        engine.snippet_selector = *selector;
    }
    if (const auto path = string_value(value, "results_path")) engine.results_path = *path;
    if (const auto path = string_value(value, "title_path")) engine.title_path = *path;
    if (const auto path = string_value(value, "link_path")) engine.link_path = *path;
    if (const auto path = string_value(value, "snippet_path")) engine.snippet_path = *path;
}

json headers_json(const std::vector<std::pair<std::string, std::string>>& headers) {
    json out = json::object();
    for (const auto& [name, value] : headers) out[name] = value;
    return out;
}

json engine_json(const WebEngine& engine) {
    json out = json::object();
    out["name"] = engine.name;
    out["type"] = engine.type;
    out["method"] = engine.method;
    out["url"] = engine.url;
    out["headers"] = headers_json(engine.headers);
    if (!engine.body.empty()) out["body"] = engine.body;
    if (engine.type == "html_scrape") {
        out["result_selector"] = engine.result_selector;
        out["title_selector"] = engine.title_selector;
        out["link_selector"] = engine.link_selector;
        out["snippet_selector"] = engine.snippet_selector;
    } else if (engine.type == "json_api") {
        out["results_path"] = engine.results_path;
        out["title_path"] = engine.title_path;
        out["link_path"] = engine.link_path;
        out["snippet_path"] = engine.snippet_path;
    }
    return out;
}

void add_type_error(std::vector<std::string>& errors, const std::string& path,
                    const char* expected) {
    errors.push_back(path + " must be " + expected);
}

void add_range_error(std::vector<std::string>& errors, const std::string& path,
                     const std::string& range) {
    errors.push_back(path + " must be " + range);
}

// FIX-068: unknown-key allowlist check. `prefix` is the dotted section path.
void check_unknown_keys(const json& object, const std::set<std::string>& allowed,
                        const std::string& prefix, std::vector<std::string>& errors) {
    if (!object.is_object()) return;
    for (auto it = object.begin(); it != object.end(); ++it) {
        if (allowed.count(it.key()) == 0) {
            errors.push_back("unknown key '" + prefix + "." + it.key() + "'");
        }
    }
}

// Built-in engine definition as JSON (for merging partial overrides).
std::optional<json> builtin_engine_for(const std::string& name) {
    const Settings defaults = default_settings();
    for (const WebEngine& engine : defaults.web.engines) {
        if (iequal_ascii(engine.name, name)) return engine_json(engine);
    }
    return std::nullopt;
}

const std::set<std::string>& root_keys() {
    static const std::set<std::string> keys = {"web", "audit", "code_graph", "inspect",
                                               "refactor"};
    return keys;
}
const std::set<std::string>& web_keys() {
    static const std::set<std::string> keys = {"engines", "search_order", "fallback_on_empty",
                                               "fetch", "accept_language"};
    return keys;
}
const std::set<std::string>& web_fetch_keys() {
    static const std::set<std::string> keys = {"max_redirects", "timeout_ms"};
    return keys;
}
const std::set<std::string>& web_engine_keys() {
    static const std::set<std::string> keys = {
        "name", "type", "method", "url", "headers", "body", "result_selector",
        "title_selector", "link_selector", "snippet_selector", "results_path",
        "title_path", "link_path", "snippet_path"};
    return keys;
}
const std::set<std::string>& audit_keys() {
    static const std::set<std::string> keys = {
        "secret_patterns", "entropy_threshold", "oversized_function_lines",
        "god_class_methods", "allow_linter", "complexity_warn", "complexity_high",
        "max_nesting_depth", "complexity_spike_delta"};
    return keys;
}
const std::set<std::string>& code_graph_keys() {
    static const std::set<std::string> keys = {"exclude", "max_file_bytes"};
    return keys;
}
const std::set<std::string>& inspect_keys() {
    static const std::set<std::string> keys = {"ocr_lang_default", "tesseract_path",
                                               "pdftotext_path"};
    return keys;
}
const std::set<std::string>& refactor_keys() {
    static const std::set<std::string> keys = {"fuzzy_threshold", "backup_keep_days"};
    return keys;
}

}  // namespace

Settings default_settings() {
    Settings out;

    WebEngine exa;
    exa.name = "exa";
    exa.type = "exa";
    exa.method = "POST";
    exa.url = "https://api.exa.ai/search";
    exa.headers = {{"x-api-key", "{env:EXA_API_KEY}"},
                   {"Content-Type", "application/json"},
                   {"Accept", "application/json"}};
    exa.body = {{"query", "{query}"},
                {"numResults", "{max_results}"},
                {"contents", {{"highlights", true}}}};

    WebEngine ddg;
    ddg.name = "ddg";
    ddg.type = "html_scrape";
    ddg.method = "GET";
    ddg.url = "https://html.duckduckgo.com/html/?q={query}";
    ddg.headers = {
        {"Accept", "text/html,application/xhtml+xml,application/xml;q=0.9,*/*;q=0.8"},
        {"Accept-Language", "en-US,en;q=0.9"},
    };
    ddg.result_selector = ".result";
    ddg.title_selector = ".result__a";
    ddg.link_selector = ".result__a";
    ddg.snippet_selector = ".result__snippet";

    out.web.engines = {std::move(exa), std::move(ddg)};
    out.web.search_order = {"exa", "ddg"};
    out.web.accept_language = "en-US,en;q=0.9";
    return out;
}

Settings load_from_file(const std::filesystem::path& path) {
    Settings out = default_settings();
    const auto text = platform::read_file_text(path, 1024 * 1024);
    if (!text) return out;
    const json root = json::parse(*text, nullptr, false);
    if (root.is_discarded() || !root.is_object()) return out;

    if (const auto web = root.find("web"); web != root.end() && web->is_object()) {
        if (const auto engines = web->find("engines");
            engines != web->end() && engines->is_array()) {
            for (const auto& item : *engines) {
                const auto name = string_value(item, "name");
                if (!name || name->empty()) continue;
                auto found = std::find_if(out.web.engines.begin(), out.web.engines.end(),
                                          [&](const WebEngine& engine) {
                                              return iequal_ascii(engine.name, *name);
                                          });
                if (found == out.web.engines.end()) {
                    out.web.engines.push_back(generic_engine(*name));
                    found = out.web.engines.end() - 1;
                }
                apply_engine(*found, item);
            }
        }
        const bool has_order = web->find("search_order") != web->end();
        if (has_order) {
            if (const auto order = web->find("search_order");
                order != web->end() && order->is_array()) {
                out.web.search_order = string_array(*order);
            }
        } else {
            out.web.search_order.clear();
            for (const auto& engine : out.web.engines) out.web.search_order.push_back(engine.name);
        }
        if (const auto fallback = bool_value(*web, "fallback_on_empty")) {
            out.web.fallback_on_empty = *fallback;
        }
        if (const auto lang = string_value(*web, "accept_language"); lang && !lang->empty()) {
            std::string cleaned;
            cleaned.reserve(lang->size());
            for (const char c : *lang) {
                if (c != '\r' && c != '\n' && c != '\0') cleaned.push_back(c);
            }
            while (!cleaned.empty() && (cleaned.front() == ' ' || cleaned.front() == '\t')) {
                cleaned.erase(cleaned.begin());
            }
            while (!cleaned.empty() && (cleaned.back() == ' ' || cleaned.back() == '\t')) {
                cleaned.pop_back();
            }
            if (!cleaned.empty()) out.web.accept_language = cleaned;
        }
        if (const auto fetch = web->find("fetch");
            fetch != web->end() && fetch->is_object()) {
            if (const auto redirects = integer_value(*fetch, "max_redirects")) {
                out.web.max_redirects = std::clamp<std::int64_t>(*redirects, 1, 10);
            }
            if (const auto timeout = integer_value(*fetch, "timeout_ms")) {
                out.web.timeout_ms = std::clamp<std::int64_t>(*timeout, 1000, 60000);
            }
        }
    }

    if (const auto audit = root.find("audit"); audit != root.end() && audit->is_object()) {
        if (const auto patterns = audit->find("secret_patterns");
            patterns != audit->end() && patterns->is_array()) {
            out.audit.secret_patterns = string_array(*patterns);
        }
        if (const auto threshold = number_value(*audit, "entropy_threshold")) {
            out.audit.entropy_threshold = std::clamp(*threshold, 3.0, 6.0);
        }
        if (const auto lines = integer_value(*audit, "oversized_function_lines")) {
            out.audit.oversized_function_lines = static_cast<std::size_t>(
                std::clamp<std::int64_t>(*lines, 20, 500));
        }
        if (const auto methods = integer_value(*audit, "god_class_methods")) {
            out.audit.god_class_methods = static_cast<std::size_t>(
                std::clamp<std::int64_t>(*methods, 5, 100));
        }
        if (const auto allow = bool_value(*audit, "allow_linter")) {
            out.audit.allow_linter = *allow;
        }
        if (const auto warn = integer_value(*audit, "complexity_warn")) {
            out.audit.complexity_warn = static_cast<std::size_t>(
                std::clamp<std::int64_t>(*warn, 1, 500));
        }
        if (const auto high = integer_value(*audit, "complexity_high")) {
            out.audit.complexity_high = static_cast<std::size_t>(
                std::clamp<std::int64_t>(*high, 1, 1000));
        }
        if (const auto depth = integer_value(*audit, "max_nesting_depth")) {
            out.audit.max_nesting_depth = static_cast<std::size_t>(
                std::clamp<std::int64_t>(*depth, 1, 64));
        }
        if (const auto delta = integer_value(*audit, "complexity_spike_delta")) {
            out.audit.complexity_spike_delta = static_cast<std::size_t>(
                std::clamp<std::int64_t>(*delta, 1, 100));
        }
    }

    if (const auto graph = root.find("code_graph");
        graph != root.end() && graph->is_object()) {
        if (const auto exclude = graph->find("exclude");
            exclude != graph->end() && exclude->is_array()) {
            out.code_graph.exclude = string_array(*exclude);
        }
        if (const auto max_bytes = integer_value(*graph, "max_file_bytes")) {
            out.code_graph.max_file_bytes = static_cast<std::uint64_t>(
                std::clamp<std::int64_t>(*max_bytes, 64 * 1024, 16 * 1024 * 1024));
        }
    }

    if (const auto inspect = root.find("inspect");
        inspect != root.end() && inspect->is_object()) {
        if (const auto lang = string_value(*inspect, "ocr_lang_default")) {
            out.inspect.ocr_lang_default = *lang;
        }
        if (const auto configured_path = string_value(*inspect, "tesseract_path")) {
            out.inspect.tesseract_path = *configured_path;
        }
        if (const auto configured_path = string_value(*inspect, "pdftotext_path")) {
            out.inspect.pdftotext_path = *configured_path;
        }
    }

    if (const auto refactor = root.find("refactor");
        refactor != root.end() && refactor->is_object()) {
        if (const auto threshold = number_value(*refactor, "fuzzy_threshold")) {
            out.refactor.fuzzy_threshold = std::clamp(*threshold, 0.5, 0.99);
        }
        if (const auto days = integer_value(*refactor, "backup_keep_days")) {
            out.refactor.backup_keep_days = std::max<std::int64_t>(*days, 0);
        }
    }
    return out;
}

const Settings& load() { return instance(); }

namespace {

// Same as load_from_file but reports parse failures instead of silently
// returning defaults, so hot reload can keep the last valid settings.
bool load_from_file_checked(const std::filesystem::path& path, Settings& out) {
    const auto text = platform::read_file_text(path, 1024 * 1024);
    if (!text) return false;
    const json root = json::parse(*text, nullptr, false);
    if (root.is_discarded() || !root.is_object()) return false;
    // Reuse the tolerant loader; only the parse-outcome distinction matters.
    Settings loaded = default_settings();
    // load_from_file re-reads the file; cheap (<= 1 MiB) and keeps one parser.
    loaded = load_from_file(path);
    out = std::move(loaded);
    return true;
}

}  // namespace

const Settings& instance() {
    static std::mutex mutex;
    static Settings cached = default_settings();
    static const std::filesystem::path path = platform::vibezoo_home() / L"config.json";
    static bool initialized = false;
    static std::filesystem::file_time_type last_write{};
    static std::uintmax_t last_size = 0;
    static std::chrono::steady_clock::time_point last_check{};

    std::lock_guard<std::mutex> lock(mutex);
    const auto now = std::chrono::steady_clock::now();
    if (initialized && now - last_check < std::chrono::seconds(1)) return cached;
    last_check = now;

    std::error_code ec;
    const bool exists = std::filesystem::exists(path, ec);
    const std::filesystem::file_time_type write_time =
        exists ? std::filesystem::last_write_time(path, ec)
               : std::filesystem::file_time_type{};
    ec.clear();
    const std::uintmax_t size = exists ? std::filesystem::file_size(path, ec) : 0;
    if (!initialized || write_time != last_write || size != last_size) {
        initialized = true;
        last_write = write_time;
        last_size = size;
        if (!exists) {
            cached = default_settings();
        } else {
            Settings loaded;
            // FIX-068: a parse failure keeps the last valid settings.
            if (load_from_file_checked(path, loaded)) cached = std::move(loaded);
        }
    }
    return cached;
}

json default_config_json() {
    const Settings defaults = default_settings();
    json web = json::object();
    web["engines"] = json::array();
    for (const auto& engine : defaults.web.engines) web["engines"].push_back(engine_json(engine));
    web["search_order"] = defaults.web.search_order;
    web["fallback_on_empty"] = defaults.web.fallback_on_empty;
    web["accept_language"] = defaults.web.accept_language;
    web["fetch"] = {{"max_redirects", defaults.web.max_redirects},
                    {"timeout_ms", defaults.web.timeout_ms}};

    json audit = json::object();
    audit["secret_patterns"] = defaults.audit.secret_patterns;
    audit["entropy_threshold"] = defaults.audit.entropy_threshold;
    audit["oversized_function_lines"] = defaults.audit.oversized_function_lines;
    audit["god_class_methods"] = defaults.audit.god_class_methods;
    audit["allow_linter"] = defaults.audit.allow_linter;
    audit["complexity_warn"] = defaults.audit.complexity_warn;
    audit["complexity_high"] = defaults.audit.complexity_high;
    audit["max_nesting_depth"] = defaults.audit.max_nesting_depth;
    audit["complexity_spike_delta"] = defaults.audit.complexity_spike_delta;

    json graph = json::object();
    graph["exclude"] = defaults.code_graph.exclude;
    graph["max_file_bytes"] = defaults.code_graph.max_file_bytes;

    json inspect = json::object();
    inspect["ocr_lang_default"] = defaults.inspect.ocr_lang_default;
    inspect["tesseract_path"] = defaults.inspect.tesseract_path;
    inspect["pdftotext_path"] = defaults.inspect.pdftotext_path;

    json refactor = json::object();
    refactor["fuzzy_threshold"] = defaults.refactor.fuzzy_threshold;
    refactor["backup_keep_days"] = defaults.refactor.backup_keep_days;

    return {{"web", std::move(web)},
            {"audit", std::move(audit)},
            {"code_graph", std::move(graph)},
            {"inspect", std::move(inspect)},
            {"refactor", std::move(refactor)}};
}

ValidationResult validate_document(const json& document) {
    ValidationResult result;
    if (!document.is_object()) {
        result.valid = false;
        result.errors.push_back("config.json must contain a JSON object");
        return result;
    }

    for (auto it = document.begin(); it != document.end(); ++it) {
        if (root_keys().count(it.key()) == 0) {
            result.errors.push_back("unknown key '" + it.key() + "'");
        }
    }

    std::set<std::string> engine_names = {"exa", "ddg"};
    std::set<std::string> declared_engine_names;
    if (const auto web = document.find("web"); web != document.end()) {
        if (!web->is_object()) {
            add_type_error(result.errors, "web", "an object");
        } else {
            check_unknown_keys(*web, web_keys(), "web", result.errors);
            if (const auto engines = web->find("engines"); engines != web->end()) {
                if (!engines->is_array()) {
                    add_type_error(result.errors, "web.engines", "an array");
                } else {
                    for (std::size_t i = 0; i < engines->size(); ++i) {
                        const auto& raw = (*engines)[static_cast<std::size_t>(i)];
                        const std::string prefix = "web.engines[" + std::to_string(i) + "]";
                        if (!raw.is_object()) {
                            result.errors.push_back(prefix + " must be an object");
                            continue;
                        }
                        check_unknown_keys(raw, web_engine_keys(), prefix, result.errors);
                        const auto name = string_value(raw, "name");
                        if (!name || name->empty()) {
                            result.errors.push_back(prefix + ".name must be a non-empty string");
                        } else if (!declared_engine_names.insert(lower(*name)).second) {
                            result.errors.push_back("duplicate engine name: " + *name);
                        }
                        if (name && !name->empty()) engine_names.insert(lower(*name));
                        // Built-in engine overrides (exa/ddg) merge over the
                        // built-in definition before validation, so documented
                        // partial overrides like {"name":"ddg","url":"..."}
                        // validate as a complete engine.
                        json effective = raw;
                        if (name && !name->empty()) {
                            if (const auto builtin = builtin_engine_for(*name)) {
                                json merged = *builtin;
                                for (auto it = raw.begin(); it != raw.end(); ++it) {
                                    merged[it.key()] = it.value();
                                }
                                effective = std::move(merged);
                            }
                        }
                        const auto type = string_value(effective, "type");
                        if (!type || (*type != "html_scrape" && *type != "json_api" &&
                                      *type != "exa")) {
                            result.errors.push_back(prefix + ".type must be html_scrape, json_api, or exa");
                        }
                        const auto url = string_value(effective, "url");
                        if (!url || url->empty()) {
                            result.errors.push_back(prefix + ".url must be a non-empty string");
                        } else if (!is_http_url(*url)) {
                            result.errors.push_back(prefix + ".url scheme must be http or https");
                        }
                        if (const auto method = effective.find("method");
                            method != effective.end()) {
                            if (!method->is_string()) {
                                add_type_error(result.errors, prefix + ".method", "a string");
                            } else {
                                const std::string verb = upper(method->get<std::string>());
                                if (verb != "GET" && verb != "POST") {
                                    result.errors.push_back(prefix +
                                                            ".method must be GET or POST");
                                }
                            }
                        }
                        if (const auto headers = effective.find("headers");
                            headers != effective.end()) {
                            if (!headers->is_object()) {
                                add_type_error(result.errors, prefix + ".headers", "an object");
                            } else {
                                for (auto it = headers->begin(); it != headers->end(); ++it) {
                                    if (!it.value().is_string()) {
                                        result.errors.push_back(prefix + ".headers." + it.key() +
                                                                 " must be a string");
                                    }
                                }
                            }
                        }
                        if (const auto body = effective.find("body");
                            body != effective.end() && !body->is_object()) {
                            add_type_error(result.errors, prefix + ".body", "an object");
                        }
                        if (type && *type == "html_scrape") {
                            for (const char* key : {"result_selector", "title_selector",
                                                    "link_selector", "snippet_selector"}) {
                                const auto value = string_value(effective, key);
                                if (!value || value->empty()) {
                                    result.errors.push_back(prefix + "." + key +
                                                           " must be a non-empty string");
                                }
                            }
                        } else if (type && *type == "json_api") {
                            for (const char* key : {"results_path", "title_path", "link_path"}) {
                                const auto value = string_value(effective, key);
                                if (!value || !valid_dot_path(*value)) {
                                    result.errors.push_back(prefix + "." + key +
                                                           " must be a non-empty dot-path");
                                }
                            }
                            // snippet_path is optional (FIX-080 #7).
                            if (const auto snippet = effective.find("snippet_path");
                                snippet != effective.end()) {
                                const auto value = string_value(effective, "snippet_path");
                                if (!value || !valid_dot_path(*value)) {
                                    result.errors.push_back(
                                        prefix +
                                        ".snippet_path must be a non-empty dot-path when present");
                                }
                            }
                        }
                    }
                }
            }
            if (const auto accept = web->find("accept_language");
                accept != web->end()) {
                if (!accept->is_string() || accept->get<std::string>().empty()) {
                    add_type_error(result.errors, "web.accept_language",
                                   "a non-empty string");
                }
            }
            if (const auto order = web->find("search_order"); order != web->end()) {
                if (!order->is_array()) {
                    add_type_error(result.errors, "web.search_order", "an array of strings");
                } else {
                    for (const auto& item : *order) {
                        if (!item.is_string()) {
                            result.errors.push_back("web.search_order entries must be strings");
                        } else if (!engine_names.contains(lower(item.get<std::string>()))) {
                            result.errors.push_back("web.search_order references unknown engine: " +
                                                     item.get<std::string>());
                        }
                    }
                }
            }
            if (const auto fallback = web->find("fallback_on_empty");
                fallback != web->end() && !fallback->is_boolean()) {
                add_type_error(result.errors, "web.fallback_on_empty", "a boolean");
            }
            if (const auto fetch = web->find("fetch"); fetch != web->end()) {
                if (!fetch->is_object()) {
                    add_type_error(result.errors, "web.fetch", "an object");
                } else {
                    check_unknown_keys(*fetch, web_fetch_keys(), "web.fetch", result.errors);
                    if (const auto redirects = fetch->find("max_redirects");
                        redirects != fetch->end()) {
                        if (!redirects->is_number_integer()) {
                            add_type_error(result.errors, "web.fetch.max_redirects", "an integer");
                        } else if (const auto value = integer_value(*fetch, "max_redirects");
                                   value && (*value < 1 || *value > 10)) {
                            add_range_error(result.errors, "web.fetch.max_redirects", "between 1 and 10");
                        }
                    }
                    if (const auto timeout = fetch->find("timeout_ms"); timeout != fetch->end()) {
                        if (!timeout->is_number_integer()) {
                            add_type_error(result.errors, "web.fetch.timeout_ms", "an integer");
                        } else if (const auto value = integer_value(*fetch, "timeout_ms");
                                   value && (*value < 1000 || *value > 60000)) {
                            add_range_error(result.errors, "web.fetch.timeout_ms", "between 1000 and 60000");
                        }
                    }
                }
            }
        }
    }

    if (const auto audit = document.find("audit"); audit != document.end()) {
        if (!audit->is_object()) {
            add_type_error(result.errors, "audit", "an object");
        } else {
            check_unknown_keys(*audit, audit_keys(), "audit", result.errors);
            if (const auto patterns = audit->find("secret_patterns"); patterns != audit->end()) {
                if (!patterns->is_array()) {
                    add_type_error(result.errors, "audit.secret_patterns", "an array of strings");
                } else {
                    for (std::size_t i = 0; i < patterns->size(); ++i) {
                        const auto& pattern = (*patterns)[static_cast<std::size_t>(i)];
                        if (!pattern.is_string()) {
                            result.errors.push_back("audit.secret_patterns entries must be strings");
                            continue;
                        }
                        try {
                            std::regex compiled(regex_pattern(pattern.get<std::string>()),
                                                std::regex::icase);
                            (void)compiled;
                        } catch (const std::regex_error&) {
                            result.errors.push_back("audit.secret_patterns[" +
                                                     std::to_string(i) + "] is not a valid regex");
                        }
                    }
                }
            }
            if (const auto threshold = audit->find("entropy_threshold");
                threshold != audit->end()) {
                if (!threshold->is_number()) {
                    add_type_error(result.errors, "audit.entropy_threshold", "a number");
                } else if (const auto value = number_value(*audit, "entropy_threshold");
                           value && (*value < 3.0 || *value > 6.0)) {
                    add_range_error(result.errors, "audit.entropy_threshold", "between 3.0 and 6.0");
                }
            }
            if (const auto lines = audit->find("oversized_function_lines");
                lines != audit->end()) {
                if (!lines->is_number_integer()) {
                    add_type_error(result.errors, "audit.oversized_function_lines", "an integer");
                } else if (const auto value = integer_value(*audit, "oversized_function_lines");
                           value && (*value < 20 || *value > 500)) {
                    add_range_error(result.errors, "audit.oversized_function_lines", "between 20 and 500");
                }
            }
            if (const auto methods = audit->find("god_class_methods"); methods != audit->end()) {
                if (!methods->is_number_integer()) {
                    add_type_error(result.errors, "audit.god_class_methods", "an integer");
                } else if (const auto value = integer_value(*audit, "god_class_methods");
                           value && (*value < 5 || *value > 100)) {
                    add_range_error(result.errors, "audit.god_class_methods", "between 5 and 100");
                }
            }
            if (const auto allow = audit->find("allow_linter"); allow != audit->end()) {
                if (!allow->is_boolean()) {
                    add_type_error(result.errors, "audit.allow_linter", "a boolean");
                }
            }
            struct IntegerBound {
                const char* key;
                std::int64_t minimum;
                std::int64_t maximum;
                const char* range;
            };
            for (const auto& bound : {
                     IntegerBound{"complexity_warn", 1, 500, "between 1 and 500"},
                     IntegerBound{"complexity_high", 1, 1000, "between 1 and 1000"},
                     IntegerBound{"max_nesting_depth", 1, 64, "between 1 and 64"},
                     IntegerBound{"complexity_spike_delta", 1, 100, "between 1 and 100"},
                 }) {
                const auto entry = audit->find(bound.key);
                if (entry == audit->end()) continue;
                const std::string path = std::string("audit.") + bound.key;
                if (!entry->is_number_integer()) {
                    add_type_error(result.errors, path, "an integer");
                } else if (const auto value = integer_value(*audit, bound.key);
                           value && (*value < bound.minimum || *value > bound.maximum)) {
                    add_range_error(result.errors, path, bound.range);
                }
            }
        }
    }

    if (const auto graph = document.find("code_graph"); graph != document.end()) {
        if (!graph->is_object()) {
            add_type_error(result.errors, "code_graph", "an object");
        } else {
            check_unknown_keys(*graph, code_graph_keys(), "code_graph", result.errors);
            if (const auto exclude = graph->find("exclude"); exclude != graph->end()) {
                if (!exclude->is_array()) {
                    add_type_error(result.errors, "code_graph.exclude", "an array of strings");
                } else {
                    for (const auto& item : *exclude) {
                        if (!item.is_string()) {
                            result.errors.push_back("code_graph.exclude entries must be strings");
                        }
                    }
                }
            }
            if (const auto max_bytes = graph->find("max_file_bytes"); max_bytes != graph->end()) {
                if (!max_bytes->is_number_integer()) {
                    add_type_error(result.errors, "code_graph.max_file_bytes", "an integer");
                } else if (const auto value = integer_value(*graph, "max_file_bytes");
                           value && (*value < 64 * 1024 || *value > 16 * 1024 * 1024)) {
                    add_range_error(result.errors, "code_graph.max_file_bytes",
                                    "between 65536 and 16777216");
                }
            }
        }
    }

    if (const auto inspect = document.find("inspect"); inspect != document.end()) {
        if (!inspect->is_object()) {
            add_type_error(result.errors, "inspect", "an object");
        } else {
            check_unknown_keys(*inspect, inspect_keys(), "inspect", result.errors);
            for (const char* key : {"ocr_lang_default", "tesseract_path", "pdftotext_path"}) {
                if (const auto value = inspect->find(key);
                    value != inspect->end() && !value->is_string()) {
                    add_type_error(result.errors, std::string("inspect.") + key, "a string");
                }
            }
            for (const char* key : {"tesseract_path", "pdftotext_path"}) {
                const auto value = string_value(*inspect, key);
                if (!value || value->empty()) continue;
                const std::filesystem::path configured_path = platform::path_from_utf8(*value);
                std::error_code ec;
                if (!configured_path.is_absolute() || !std::filesystem::is_regular_file(configured_path, ec)) {
                    result.errors.push_back(std::string("inspect.") + key +
                                             " must be an absolute path to an existing file");
                }
            }
        }
    }

    if (const auto refactor = document.find("refactor"); refactor != document.end()) {
        if (!refactor->is_object()) {
            add_type_error(result.errors, "refactor", "an object");
        } else {
            check_unknown_keys(*refactor, refactor_keys(), "refactor", result.errors);
            if (const auto threshold = refactor->find("fuzzy_threshold");
                threshold != refactor->end()) {
                if (!threshold->is_number()) {
                    add_type_error(result.errors, "refactor.fuzzy_threshold", "a number");
                } else if (const auto value = number_value(*refactor, "fuzzy_threshold");
                           value && (*value < 0.5 || *value > 0.99)) {
                    add_range_error(result.errors, "refactor.fuzzy_threshold", "between 0.5 and 0.99");
                }
            }
            if (const auto days = refactor->find("backup_keep_days"); days != refactor->end()) {
                if (!days->is_number_integer()) {
                    add_type_error(result.errors, "refactor.backup_keep_days", "an integer");
                } else if (const auto value = integer_value(*refactor, "backup_keep_days");
                           value && *value < 0) {
                    add_range_error(result.errors, "refactor.backup_keep_days", "zero or greater");
                }
            }
        }
    }

    result.valid = result.errors.empty();
    return result;
}

ValidationResult validate_file(const std::filesystem::path& path) {
    std::error_code ec;
    if (!std::filesystem::exists(path, ec)) {
        ValidationResult result;
        result.valid = true;
        result.exists = false;
        result.warnings.push_back("config.json not found; using built-in defaults");
        return result;
    }
    const auto text = platform::read_file_text(path, 1024 * 1024);
    if (!text) {
        ValidationResult result;
        result.valid = false;
        result.errors.push_back("config.json is unreadable or larger than 1 MiB");
        return result;
    }
    const json document = json::parse(*text, nullptr, false);
    if (document.is_discarded()) {
        ValidationResult result;
        result.valid = false;
        result.errors.push_back("config.json is not valid JSON");
        return result;
    }
    return validate_document(document);
}

}  // namespace vibezoo::settings
