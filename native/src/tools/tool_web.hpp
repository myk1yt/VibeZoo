// VibeZoo native -- vz_web handler (search / fetch).
#pragma once

#include <functional>
#include <string>
#include <vector>

#include "mcp/mcp_stdio.hpp"
#include "settings.hpp"
#include "web/http_client.hpp"

namespace vibezoo::tools {

struct SearchHit {
    std::string title;
    std::string url;
    std::string snippet;
};

struct HtmlSelectors {
    std::string result;
    std::string title;
    std::string link;
    std::string snippet;
};

struct JsonApiPaths {
    std::string results;
    std::string title;
    std::string link;
    std::string snippet;
};

std::vector<SearchHit> parse_ddg_html(const std::string& html, int max_results);
std::vector<SearchHit> parse_html_scrape(const std::string& html, const HtmlSelectors& selectors,
                                         int max_results);
std::vector<SearchHit> parse_json_api_results(const mcp::json& document,
                                              const JsonApiPaths& paths, int max_results);
bool prepare_json_api_request(const settings::WebEngine& engine, const std::string& query,
                              int max_results, web::HttpRequest& request, std::string& error);
bool validate_engine_url(const settings::WebEngine& engine, const std::string& query,
                         int max_results, std::string& error);

struct SearchPlanResult {
    std::vector<SearchHit> hits;
    std::string engine;
    std::vector<std::string> errors;
    bool all_failed = false;
    bool unknown_engine = false;
};

using SearchEngineExecutor =
    std::function<std::vector<SearchHit>(const settings::WebEngine&, std::string&)>;

std::string format_search_results(const std::string& query, const SearchPlanResult& plan);

SearchPlanResult run_search_plan(const settings::WebSettings& web, const std::string& engine,
                                 const std::string& query, int max_results,
                                 const SearchEngineExecutor& execute);

std::string ddg_empty_page_message(const std::string& html);
std::string with_system_proxy_hint(const std::string& error, const std::string& error_code,
                                   bool proxy_configured, bool proxy_opted_in);

mcp::ToolResult handle_web(const mcp::json& args, mcp::ServerContext& ctx);

}  // namespace vibezoo::tools
