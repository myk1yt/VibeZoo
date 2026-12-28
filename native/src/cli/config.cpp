#include "cli/config.hpp"

#include <cstdio>

#include "platform/platform.hpp"
#include "settings.hpp"

namespace vibezoo::cli {

int run_config_cli(const std::vector<std::string>& args) {
    if (args.size() < 3) {
        std::fprintf(stderr, "usage: vibezoo config default|validate\n");
        return 2;
    }
    const std::string& action = args[2];
    if (args.size() != 3 || (action != "default" && action != "validate")) {
        std::fprintf(stderr, "usage: vibezoo config default|validate\n");
        return 2;
    }
    if (action == "default") {
        const std::string text = settings::default_config_json().dump(2) + "\n";
        std::fwrite(text.data(), 1, text.size(), stdout);
        return 0;
    }
    const auto result = settings::validate_file(platform::vibezoo_home() / "config.json");
    settings::json report = {{"valid", result.valid}, {"errors", result.errors}};
    const std::string text = report.dump(2) + "\n";
    std::fwrite(text.data(), 1, text.size(), stdout);
    return result.valid ? 0 : 1;
}

}  // namespace vibezoo::cli
