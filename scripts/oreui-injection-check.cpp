#include "ui/OreUIInjection.h"

#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <string_view>

namespace {
std::string fixture(bool worlds, bool settings) {
    std::string source = "(()=>{const t={createElement(){},useState(){},createContext(){},useContext(){}};"
        "const AR={Column:function(){}};const Dce={Provider:function(){}};const Hce=null;"
        "const re=function(){};const az={Component:function(){}};const XJ={ListItem:function(){},ItemCell:function(){},ItemMain:function(){}};"
        "const spe=function(){};const Qd=function(){};const cpe='settings';const Q=x=>x;const k=(f)=>f;";
    if (settings) {
        source += "function dpe({item:e,selectedTabFacet:n}){const m=x=>x,u='',d=true,props={onSelect:m,narrationText:u};"
            "return [t.createElement(re,{when:d},t.createElement(az.Component,{title:p}))]}";
    }
    if (worlds) {
        source += "function sde(){const [open,setOpen]=t.useState(false);const l=[];const e={};"
            "function build(){const e={imgSrc:Hce};l.push(e)}return l;"
            "return t.createElement(Dce.Provider,{value:a},null)}";
    }
    if (settings) {
        source += "function _ge(){const [n,setN]=t.useState('multiplayer');const a=[];const r={};"
            "return t.createElement(aQ,null,"
            "t.createElement(AR.Column,{wideSize:4,narrowSize:3},t.createElement(mpe,{selectedTab:n,tabs:a})),"
            "t.createElement(AR.Column,{wideSize:8,narrowSize:5,innerRef:r},"
            "t.createElement(Bge,{contentContainerRef:r},t.createElement(Sge,{selectedTab:n,tabs:a}))))}";
    }
    return source + "})();";
}

std::string dynamicFixture(bool worlds, bool settings) {
    std::string source = "(()=>{const r={createElement(){},useState(){},createContext(){},useContext(){}};"
        "const ar={Column:function(){}};const ctx={Provider:function(){}};const icon=null;"
        "const wait=function(){};const spinner={Component:function(){}};";
    if (settings) {
        source += "function itemRenderer({item:itemArg,selectedTabFacet:facet}){const selection=value=>value;"
            "const narration='';const loading=true;const props={onSelect:selection,narrationText:narration};"
            "return [r.createElement(wait,{when:loading},r.createElement(spinner.Component,{title:narration}))]}";
    }
    if (worlds) {
        source += "function worldScreen(){const [open,show]=r.useState(false);const buttons=[];"
            "const entries=[];for(const item of entries){const entry={imgSrc:icon};buttons.push(entry)}return buttons;"
            "return r.createElement(ctx.Provider,{value:current},null)}";
    }
    if (settings) {
        source += "function settingsView(){const [selected,setSelected]=r.useState('multiplayer');"
            "const tabs=[];const innerRef={};return r.createElement(root,null,"
            "r.createElement(ar.Column,{wideSize:4,narrowSize:3},r.createElement(navigator,{selectedTab:selected,tabs:tabs})),"
            "r.createElement(ar.Column,{wideSize:8,narrowSize:5,innerRef:innerRef},"
            "r.createElement(bodyPanel,{contentContainerRef:innerRef},"
            "r.createElement(tabList,{selectedTab:selected,tabs:tabs}))))}";
    }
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
    if (argc != 2) return 2;
    auto outputDirectory = std::filesystem::path(argv[1]);
    std::filesystem::create_directories(outputDirectory);
    std::string const pageScript =
        "const bedlinkPage={title:'Lobby',labels:{create_room:'Create room'},Panel:function(){},"
        "SettingsCreatePanel:function(){}};";

    auto both = bedlink::ui::oreui::injectPages(fixture(true, true), pageScript);
    bool ok = require(both.worlds && both.settings, "Expected both page injections to succeed.")
        && require(count(both.source, "const bedlinkPage=") == 1, "Expected one module-scoped page script.")
        && require(both.source.find("selectedTab:n,tabs:a") != std::string::npos,
            "Settings injection must preserve the original OreUI selected tab.")
        && require(both.source.find("const bedlinkPage=") > both.source.find("(()=>{"),
            "Page script must remain inside the bundle module wrapper.")
        && write(outputDirectory / "both-pages.js", both.source);

    auto worlds = bedlink::ui::oreui::injectPages(fixture(true, false), pageScript);
    ok = require(worlds.worlds && !worlds.settings, "World-page injection must work independently.")
        && require(count(worlds.source, "const bedlinkPage=") == 1, "World-only output must include one page script.")
        && write(outputDirectory / "world-page.js", worlds.source) && ok;

    auto settings = bedlink::ui::oreui::injectPages(fixture(false, true), pageScript);
    ok = require(!settings.worlds && settings.settings, "Settings injection must work independently.")
        && require(count(settings.source, "const bedlinkPage=") == 1, "Settings-only output must include one page script.")
        && write(outputDirectory / "settings-page.js", settings.source) && ok;

    auto dynamic = bedlink::ui::oreui::injectPages(dynamicFixture(true, true), pageScript);
    ok = require(dynamic.worlds && dynamic.settings, "Semantic anchors must support renamed bundle identifiers.")
        && require(count(dynamic.source, "const bedlinkPage=") == 1, "Dynamic output must include one page script.")
        && require(dynamic.source.find("selectedTab:selected,tabs:tabs") != std::string::npos,
            "Dynamic settings injection must preserve the current tab.")
        && write(outputDirectory / "dynamic-pages.js", dynamic.source) && ok;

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
