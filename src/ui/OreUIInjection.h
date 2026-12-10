#pragma once

#include <string>

namespace bedlink::ui::oreui {
struct InjectionResult {
    std::string source;
    bool        worlds = false;
    bool        settings = false;
};

InjectionResult injectPages(std::string source, std::string const& pageScript);
} // namespace bedlink::ui::oreui
