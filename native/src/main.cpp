// VibeZoo native -- CLI entrypoint (blueprint §3.1, §7.1).
#include "version.hpp"

#include <cstdio>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include "cli/cli_helpers.hpp"
#include "cli/config.hpp"
#include "cli/doctor.hpp"
#include "install/installer.hpp"
#include "mcp/mcp_stdio.hpp"
#include "mcp/tool_schemas.hpp"
#include "platform/i18n.hpp"
#include "platform/platform.hpp"
#include "platform/process.hpp"

namespace {

std::vector<std::string> to_utf8_args(int argc, wchar_t** wargv) {
    std::vector<std::string> args;
    args.reserve(static_cast<std::size_t>(argc));
    for (int i = 0; i < argc; ++i) {
        args.push_back(vibezoo::platform::utf16_to_utf8(wargv[i]));
    }
    return args;
}

std::vector<std::string> to_utf8_args(int argc, char** argv) {
    std::vector<std::string> args;
    args.reserve(static_cast<std::size_t>(argc));
    for (int i = 0; i < argc; ++i) args.emplace_back(argv[i]);
    return args;
}

void print_help(std::FILE* stream, std::string_view command) {
    const std::string text = vibezoo::i18n::help_text(command);
    std::fwrite(text.data(), 1, text.size(), stream);
}

int print_usage_line() {
    std::fprintf(stderr, "%s\n", vibezoo::i18n::tr(vibezoo::i18n::Msg::CliUsage).data());
    return 2;
}

// `--help`/`-h` anywhere after the command wins over other flags.
bool wants_help(const std::vector<std::string>& args) {
    for (std::size_t i = 2; i < args.size(); ++i) {
        if (args[i] == "--help" || args[i] == "-h") return true;
    }
    return false;
}

bool is_help_page_command(std::string_view cmd) {
    return cmd == "--version" || cmd == "serve-stdio" || cmd == "install" ||
           cmd == "uninstall" || cmd == "doctor" || cmd == "config" ||
           cmd == "list-tools" || cmd == "error";
}

}  // namespace

#ifdef _WIN32
int wmain(int argc, wchar_t** wargv) {
    vibezoo::platform::prepare_standard_streams();  // blueprint §3.1: VERY FIRST
    const std::vector<std::string> args = to_utf8_args(argc, wargv);
#else
int main(int argc, char** argv) {
    vibezoo::platform::prepare_standard_streams();
    const std::vector<std::string> args = to_utf8_args(argc, argv);
#endif
    using namespace vibezoo;

    if (args.size() < 2) {
        print_help(stderr, "");  // bare invocation: full help on stderr, exit 2
        return 2;
    }

    const std::string& cmd = args[1];

    if (cmd == "--help" || cmd == "-h") {
        print_help(stdout, "");
        return 0;
    }
    if (is_help_page_command(cmd) && wants_help(args)) {
        print_help(stdout, cmd);
        return 0;
    }

    if (cmd == "--version") {
        const bool json = args.size() >= 3 && args[2] == "--json";
        if (json) {
            std::printf(
                "{\"name\":\"vibezoo\",\"version\":\"%s\",\"protocolVersion\":"
                "\"2025-06-18\",\"toolCount\":6}\n",
                VIBEZOO_VERSION);
        } else {
            std::printf("vibezoo %s\n", VIBEZOO_VERSION);
        }
        return 0;
    }

    if (cmd == "serve-stdio") {
        // ZC-1(c): process-wide Job Object (kill-on-close) before any child.
        platform::register_process_job();

        mcp::ServerContext ctx;
        ctx.debug = platform::is_debug();
        std::error_code ec;
        ctx.workspace_root = platform::path_to_utf8(
                                 platform::canonical_or_lexical(
                                     std::filesystem::current_path(ec)));
        if (ec) ctx.workspace_root.clear();

        mcp::StdioServer server(ctx);
        return server.run(std::cin, stdout);  // 0 on stdin EOF / broken pipe
    }

    // Phase 4 CLI surfaces: 0 success, 1 runtime error, 2 invalid args.
    if (cmd == "install") return install::run_install_cli(args);
    if (cmd == "uninstall") return install::run_uninstall_cli(args);
    if (cmd == "doctor") return cli::run_doctor_cli(args);
    if (cmd == "config") return cli::run_config_cli(args);
    if (cmd == "list-tools") return cli::run_list_tools_cli(args);
    if (cmd == "error") return cli::run_error_cli(args);

    return print_usage_line();
}
