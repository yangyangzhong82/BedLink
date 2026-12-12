#include "ui/OreUIInjection.h"

#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <string_view>

namespace {
std::string fixture(bool worlds, bool settings) {
    std::string source = "(()=>{";
    if (settings) {
        source += "function dpe({item:e,selectedTabFacet:n}){const m=onNativeSelect,u='',d=true,p='',a=x=>x,b=0,g=false,h=false;"
            "return [t.createElement(XJ.ListItem,{value:e,selected:n,onSelect:m,narrationText:u,inputLegend:u},"
            "t.createElement(XJ.ItemMain,null,t.createElement(Qd,{type:'body'}))),"
            "t.createElement(re,{when:d},t.createElement(az.Component,{title:p}))]}";
    }
    if (worlds) {
        source += "function sde(){const a=(()=>{const l=[];if(true){const e={imgSrc:Hce};l.push(e)}return l})();"
            "return t.createElement(Dce.Provider,{value:a},null)}";
    }
    if (settings) {
        source += "function _ge(){const n=Q('multiplayer'),a=[],r={};"
            "return t.createElement(aQ,null,"
            "t.createElement(AR.Column,{wideSize:4,narrowSize:3},t.createElement(mpe,{selectedTab:n,tabs:a})),"
            "t.createElement(AR.Column,{wideSize:8,narrowSize:5,innerRef:r},"
            "t.createElement(Bge,{contentContainerRef:r},t.createElement(Sge,{selectedTab:n,tabs:a}))))}";
    }
    if (worlds) source += "api.worlds=sde;";
    if (settings) source += "api.settings=_ge;api.row=dpe;";
    return source + "})();";
}

size_t count(std::string const& source, std::string_view value) {
    size_t total = 0;
    size_t pos = 0;
    while ((pos = source.find(value, pos)) != std::string::npos) {
        ++total;
        pos += value.size();
    }
    return total;
}

bool write(std::filesystem::path const& path, std::string const& source) {
    std::ofstream output(path, std::ios::binary);
    output << source;
    return output.good();
}

bool require(bool condition, std::string_view message) {
    if (!condition) std::cerr << message << '\n';
    return condition;
}
} // namespace

int main(int argc, char** argv) {
    if (argc < 2 || argc > 3) return 2;
    auto outputDirectory = std::filesystem::path(argv[1]);
    std::filesystem::create_directories(outputDirectory);
    std::ifstream page(outputDirectory / "page-script.js", std::ios::binary);
    std::string const pageScript((std::istreambuf_iterator<char>(page)), std::istreambuf_iterator<char>());
    if (!require(!pageScript.empty(), "Missing prepared LobbyPage.js")) return 1;

    auto both = bedlink::ui::oreui::injectPages(fixture(true, true), pageScript);
    bool ok = require(both.worlds && both.settings, "Expected both page injections to succeed.")
        && require(count(both.source, pageScript) == 1, "Expected one module-scoped page script.")
        && require(both.source.find("selectedTab:n,tabs:a") != std::string::npos,
            "Settings injection must preserve the original OreUI selected tab.")
        && require(both.source.find("t.createElement(Bge,{contentContainerRef:r},bedlinkOpen?") != std::string::npos,
            "The settings content must remain inside the native Bge container.")
        && require(both.source.find("typeof item.value==='string'?") != std::string::npos,
            "The settings-row predicate must tolerate non-string item IDs.")
        && require(both.source.find(pageScript) > both.source.find("(()=>{"),
            "Page script must remain inside the bundle module wrapper.")
        && write(outputDirectory / "both-pages.js", both.source);

    auto worlds = bedlink::ui::oreui::injectPages(fixture(true, false), pageScript);
    ok = require(worlds.worlds && !worlds.settings, "World-page injection must work independently.")
        && require(count(worlds.source, pageScript) == 1, "World-only output must include one page script.")
        && write(outputDirectory / "world-page.js", worlds.source) && ok;

    auto settings = bedlink::ui::oreui::injectPages(fixture(false, true), pageScript);
    ok = require(!settings.worlds && settings.settings, "Settings injection must work independently.")
        && require(count(settings.source, pageScript) == 1, "Settings-only output must include one page script.")
        && write(outputDirectory / "settings-page.js", settings.source) && ok;

    auto twice = bedlink::ui::oreui::injectPages(both.source, pageScript);
    ok = require(!twice.worlds && !twice.settings && twice.source == both.source,
        "Re-injection must leave the existing bundle intact.") && ok;

    auto renamed = fixture(true, true);
    for (auto name : {"sde", "dpe", "_ge"}) {
        size_t pos = 0;
        while ((pos = renamed.find(name, pos)) != std::string::npos) renamed[pos++] = 'Z';
    }
    auto semantic = bedlink::ui::oreui::injectPages(std::move(renamed), pageScript);
    ok = require(semantic.worlds && semantic.settings, "Renamed menu functions must use semantic anchors.")
        && write(outputDirectory / "renamed-pages.js", semantic.source) && ok;

    if (argc == 3) {
        std::ifstream bundle(argv[2], std::ios::binary);
        std::string realSource((std::istreambuf_iterator<char>(bundle)), std::istreambuf_iterator<char>());
        auto realBundle = bedlink::ui::oreui::injectPages(std::move(realSource), pageScript);
        ok = require(realBundle.worlds && realBundle.settings,
                "The current client bundle must accept both page injections.")
            && require(realBundle.source.find("},bedlinkOpen?")
                    != std::string::npos,
                "The current client bundle must retain the native settings container.")
            && require(realBundle.source.find("typeof item.value==='string'?") != std::string::npos,
                "The current client bundle must guard settings-row IDs before normalization.")
            && write(outputDirectory / "real-client-bundle.js", realBundle.source) && ok;
    }

    std::string unsupportedSource = "(()=>{const unchanged=true;})();";
    auto unsupported = bedlink::ui::oreui::injectPages(unsupportedSource, pageScript);
    ok = require(!unsupported.worlds && !unsupported.settings, "Unknown layouts must not be injected.")
        && require(unsupported.source == unsupportedSource, "Unknown layouts must be returned unchanged.") && ok;

    auto ambiguousSource = fixture(true, false);
    auto moduleEnd = ambiguousSource.rfind("})();");
    ambiguousSource.insert(moduleEnd,
        "function another(){const l=[];const e={imgSrc:Hce};l.push(e)}return l;"
        "return t.createElement(Dce.Provider,{value:a},null)}");
    auto ambiguous = bedlink::ui::oreui::injectPages(ambiguousSource, pageScript);
    ok = require(!ambiguous.worlds && !ambiguous.settings, "Ambiguous anchors must fail closed.")
        && require(ambiguous.source == ambiguousSource, "Ambiguous layouts must be returned unchanged.") && ok;

    if (!ok) return 1;
    std::cout << "OreUI injection fixtures passed.\n";
    return 0;
}
