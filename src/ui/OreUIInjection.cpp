#include "ui/OreUIInjection.h"

#include <optional>
#include <regex>
#include <string_view>
#include <utility>
#include <vector>

namespace bedlink::ui::oreui {
namespace {
constexpr std::string_view lobbyContentPattern =
    R"(return ([A-Za-z_$][A-Za-z0-9_$]*)\.createElement\(([A-Za-z_$][A-Za-z0-9_$]*)\.Provider,\{value:([A-Za-z_$][A-Za-z0-9_$]*)\})";
constexpr std::string_view lobbyButtonsPattern =
    R"(imgSrc:[A-Za-z_$][A-Za-z0-9_$]*\};[A-Za-z_$][A-Za-z0-9_$]*\.push\([A-Za-z_$][A-Za-z0-9_$]*\)\}return ([A-Za-z_$][A-Za-z0-9_$]*))";
constexpr std::string_view settingsContentPattern =
    R"(([A-Za-z_$][A-Za-z0-9_$]*)\.createElement\(([A-Za-z_$][A-Za-z0-9_$]*)\.Column,\{wideSize:8,narrowSize:5,innerRef:([A-Za-z_$][A-Za-z0-9_$]*)\},\1\.createElement\(([A-Za-z_$][A-Za-z0-9_$]*),\{contentContainerRef:([A-Za-z_$][A-Za-z0-9_$]*)\},\1\.createElement\(([A-Za-z_$][A-Za-z0-9_$]*),\{selectedTab:([A-Za-z_$][A-Za-z0-9_$]*),tabs:([A-Za-z_$][A-Za-z0-9_$]*)\}\){3})";
constexpr std::string_view settingsItemPattern =
    R"(function ([A-Za-z_$][A-Za-z0-9_$]*)\(\{item:([A-Za-z_$][A-Za-z0-9_$]*),selectedTabFacet:([A-Za-z_$][A-Za-z0-9_$]*)\}\)\{)";
constexpr std::string_view settingsNavPattern =
    R"(([A-Za-z_$][A-Za-z0-9_$]*)\.createElement\(([A-Za-z_$][A-Za-z0-9_$]*)\.Column,\{wideSize:4,narrowSize:3\},\1\.createElement\(([A-Za-z_$][A-Za-z0-9_$]*),\{selectedTab:([A-Za-z_$][A-Za-z0-9_$]*),tabs:([A-Za-z_$][A-Za-z0-9_$]*)\}\)\))";
constexpr std::string_view settingsLoadingPattern =
    R"(([A-Za-z_$][A-Za-z0-9_$]*)\.createElement\(([A-Za-z_$][A-Za-z0-9_$]*),\{when:([A-Za-z_$][A-Za-z0-9_$]*)\},\1\.createElement\(([A-Za-z_$][A-Za-z0-9_$]*)\.Component,\{title:([A-Za-z_$][A-Za-z0-9_$]*)\}\)\))";
constexpr std::string_view settingsListItemPattern =
    R"(([A-Za-z_$][A-Za-z0-9_$]*)\.createElement\(([A-Za-z_$][A-Za-z0-9_$]*)\.ListItem,\{value:[A-Za-z_$][A-Za-z0-9_$]*,selected:[A-Za-z_$][A-Za-z0-9_$]*,onSelect:[A-Za-z_$][A-Za-z0-9_$]*,narrationText:[A-Za-z_$][A-Za-z0-9_$]*,inputLegend:)";
constexpr std::string_view settingsItemMainPattern =
    R"(([A-Za-z_$][A-Za-z0-9_$]*)\.createElement\(([A-Za-z_$][A-Za-z0-9_$]*)\.ItemMain,null,([A-Za-z_$][A-Za-z0-9_$]*)\.createElement\(([A-Za-z_$][A-Za-z0-9_$]*),\{)";

struct Match {
    size_t                 pos = std::string::npos;
    size_t                 length = 0;
    std::vector<std::string> groups;
};

std::optional<Match> findRegex(std::string const& text, std::string_view pattern, size_t offset = 0) {
    if (offset > text.size()) return std::nullopt;
    std::smatch match;
    auto        begin = text.cbegin() + static_cast<std::ptrdiff_t>(offset);
    if (!std::regex_search(begin, text.cend(), match, std::regex(std::string(pattern)))) return std::nullopt;
    Match result{offset + static_cast<size_t>(match.position()), static_cast<size_t>(match.length()), {}};
    for (size_t i = 1; i < match.size(); ++i) result.groups.emplace_back(match[i].str());
    return result;
}

std::optional<Match> findUniqueRegex(std::string const& text, std::string_view pattern, size_t offset = 0) {
    auto match = findRegex(text, pattern, offset);
    if (!match || findRegex(text, pattern, match->pos + match->length)) return std::nullopt;
    return match;
}

std::optional<size_t> findUniqueLiteral(std::string const& text, std::string_view literal, size_t offset = 0) {
    auto pos = text.find(literal, offset);
    if (pos == std::string::npos || text.find(literal, pos + literal.size()) != std::string::npos) return std::nullopt;
    return pos;
}

std::optional<size_t> findLiteral(std::string const& text, std::string_view literal, size_t offset = 0) {
    auto pos = text.find(literal, offset);
    return pos == std::string::npos ? std::nullopt : std::optional<size_t>(pos);
}

std::optional<Match> findLastFunctionBefore(std::string const& text, size_t offset) {
    std::optional<Match> result;
    size_t              cursor = 0;
    while (auto match = findRegex(text, R"(function [A-Za-z_$][A-Za-z0-9_$]*\([^)]*\)\{)", cursor)) {
        if (match->pos >= offset) break;
        result = match;
        cursor = match->pos + match->length;
    }
    return result;
}

bool insertLobbyPage(std::string& js, std::string const& pageScript) {
    auto body = findUniqueRegex(js, lobbyContentPattern);
    auto row  = findUniqueRegex(js, lobbyButtonsPattern);
    auto legacyBody = findUniqueLiteral(js, "return t.createElement(Dce.Provider,{value:a}");
    auto legacyRow  = findUniqueLiteral(js, "imgSrc:Hce};l.push(e)}return l");
    auto legacyStart = findUniqueLiteral(js, "function sde(){");
    bool const legacyLayout = legacyBody && legacyRow && legacyStart;
    if (legacyLayout) {
        body = Match{*legacyBody, std::string_view("return t.createElement(Dce.Provider,{value:a}").size(), {"t", "Dce", "a"}};
        row  = Match{*legacyRow, std::string_view("imgSrc:Hce};l.push(e)}return l").size(), {"l"}};
    }
    if (!body || !row || body->pos < row->pos) return false;

    auto start = legacyLayout
        ? std::optional<Match>(Match{*legacyStart, std::string_view("function sde(){").size(), {}})
        : findLastFunctionBefore(js, body->pos);
    if (!start || start->pos >= row->pos) return false;

    auto const& react = body->groups[0];
    auto const& rows  = row->groups.front();
    auto        returnSize = std::string("return ").size() + rows.size();
    js.insert(body->pos,
        "if(bedlinkOpen)return " + react
            + ".createElement(bedlinkPage.Panel,{close:()=>bedlinkShow(false),labels:bedlinkLabels,react:" + react
            + "});");
    // 原版缓存按钮列表的生成回调，标题变化时也要刷新按钮文字和朗读提示。
    auto const rowEnd = row->pos + row->length;
    constexpr std::string_view deps = "},[";
    if (js.compare(rowEnd, deps.size(), deps) == 0) {
        js.insert(rowEnd + deps.size(), "bedlinkLabels.title,");
    }
    js.insert(
        rowEnd - returnSize,
        rows + ".unshift({variant:'secondary',text:bedlinkLabels.title,narrationSuffix:bedlinkLabels.title,"
                "onClick:()=>bedlinkShow(true)});");
    js.insert(start->pos + start->length,
        "const [bedlinkOpen,bedlinkShow]=" + react + ".useState(false);"
        "const bedlinkLabels=bedlinkPage.useLabels(" + react + ");");
    js.insert(start->pos, pageScript + "\n");
    return js.find("bedlinkPage.Panel") != std::string::npos
        && js.find("bedlinkLabels.title,narrationSuffix:bedlinkLabels.title") != std::string::npos;
}

std::string settingsRowState(std::string const& react, std::string const& item, std::string const& selectedTab) {
    // 原版 ListItem 用 Facet 订阅 value、selected 和 narrationText。
    return "const bedlink=" + react + ".useContext(bedlinkSettingsContext),"
        "bedlinkValue=Q('bedlink-create-room'),bedlinkLabel=Q(bedlink?bedlink.label:''),"
        "bedlinkMultiplayer=k(item=>{const value=item&&typeof item.value==='string'?item.value.toLowerCase().replace(/-jsonui$/,''):'';"
        "return value==='multiplayer_game'||value==='multiplayer'||value==='menu.multiplayer'||"
        "value==='options.group.multiplayer'},[],[" + item + "]),"
        "bedlinkActive=k(tab=>tab==='bedlink-create-room',[],[" + selectedTab + "]);";
}

bool insertLegacySettingsPage(std::string& js, std::string const& pageScript, bool injectScript) {
    constexpr std::string_view settingsComponent = "function _ge(){";
    constexpr std::string_view settingsNav =
        "t.createElement(AR.Column,{wideSize:4,narrowSize:3},t.createElement(mpe,{selectedTab:n,tabs:a}))";
    constexpr std::string_view settingsItem = "function dpe({item:e,selectedTabFacet:n}){";
    constexpr std::string_view settingsSelect = "onSelect:m,narrationText:u";
    constexpr std::string_view settingsLoading =
        "t.createElement(re,{when:d},t.createElement(az.Component,{title:p}))";
    constexpr std::string_view settingsContent =
        "t.createElement(AR.Column,{wideSize:8,narrowSize:5,innerRef:r},t.createElement(Bge,{contentContainerRef:r},"
        "t.createElement(Sge,{selectedTab:n,tabs:a})))";

    auto item = findUniqueLiteral(js, settingsItem);
    if (!item) return false;
    auto select  = findLiteral(js, settingsSelect, *item);
    auto loading = findLiteral(js, settingsLoading, *item);
    auto start   = findUniqueLiteral(js, settingsComponent);
    auto render  = start ? findLiteral(js, "return t.createElement(aQ,", *start) : std::nullopt;
    auto nav     = render ? findLiteral(js, settingsNav, *render) : std::nullopt;
    auto body    = nav ? findLiteral(js, settingsContent, *nav) : std::nullopt;
    if (!select || !loading || !start || !render || !nav || !body
        || !(*item < *select && *select < *loading && *loading < *start && *start < *render && *render < *nav
             && *nav < *body))
        return false;

    js.replace(*body, settingsContent.size(),
        "t.createElement(AR.Column,{wideSize:8,narrowSize:5,innerRef:r},"
        "t.createElement(Bge,{contentContainerRef:r},bedlinkOpen?"
        "t.createElement(bedlinkPage.SettingsCreatePanel,{close:()=>bedlinkShow(false),labels:bedlinkLabels,react:t}):"
        "t.createElement(Sge,{selectedTab:n,tabs:a})))");
    js.replace(*nav, settingsNav.size(),
        "t.createElement(AR.Column,{wideSize:4,narrowSize:3},t.createElement(bedlinkSettingsContext.Provider,"
        "{value:{show:bedlinkShow,label:bedlinkLabels.create_room}},"
        "t.createElement(mpe,{selectedTab:bedlinkNavTab,tabs:a})))");
    js.insert(*render,
        "const bedlinkNavTab=k((tab,open)=>open?'bedlink-create-room':tab,[],[n,Q(bedlinkOpen)]);");
    js.insert(*start + settingsComponent.size(),
        "const [bedlinkOpen,bedlinkShow]=t.useState(false);const bedlinkLabels=bedlinkPage.useLabels(t);");
    js.insert(*loading,
        "bedlink&&t.createElement(re,{when:bedlinkMultiplayer},t.createElement(XJ.ListItem,"
        "{value:bedlinkValue,selected:bedlinkActive,onSelect:()=>bedlink.show(true),"
        "narrationText:bedlinkLabel,inputLegend:a('.inputLegend'),gamepadAlias:cpe+'-bedlink-create-room'},"
        "t.createElement(XJ.ItemCell,null,t.createElement(spe,{src:b,selected:bedlinkActive,isGrayscale:g,isAccountTab:h})),"
        "t.createElement(XJ.ItemMain,null,t.createElement(Qd,{type:'body',overflowEllipsis:true},bedlink.label)))),");
    js.replace(*select, settingsSelect.size(),
        "onSelect:value=>{if(bedlink)bedlink.show(false);m(value)},narrationText:u");
    js.insert(*item + settingsItem.size(), settingsRowState("t", "e", "n"));
    js.insert(*item, "const bedlinkSettingsContext=t.createContext(null);");
    if (injectScript) {
        auto currentStart = findUniqueLiteral(js, settingsComponent);
        if (!currentStart) return false;
        js.insert(*currentStart, pageScript + "\n");
    }
    return js.find("bedlinkPage.SettingsCreatePanel") != std::string::npos
        && js.find("{selectedTab:n,tabs:a}") != std::string::npos;
}

bool insertSettingsPage(std::string& js, std::string const& pageScript, bool injectScript) {
    if (insertLegacySettingsPage(js, pageScript, injectScript)) return true;

    auto body = findUniqueRegex(js, settingsContentPattern);
    auto item = findUniqueRegex(js, settingsItemPattern);
    auto nav  = findUniqueRegex(js, settingsNavPattern);
    auto loading = item ? findRegex(js, settingsLoadingPattern, item->pos) : std::nullopt;
    auto listItem = item ? findRegex(js, settingsListItemPattern, item->pos) : std::nullopt;
    auto itemMain = item ? findRegex(js, settingsItemMainPattern, item->pos) : std::nullopt;
    auto select  = item ? findRegex(js, R"(onSelect:([A-Za-z_$][A-Za-z0-9_$]*),narrationText:([A-Za-z_$][A-Za-z0-9_$]*))", item->pos)
                        : std::nullopt;
    if (!body || !item || !nav || !loading || !listItem || !itemMain || !select
        || listItem->pos > select->pos || select->pos > itemMain->pos || itemMain->pos > loading->pos
        || loading->pos > nav->pos || nav->pos > body->pos || listItem->groups[1] != itemMain->groups[1]
        || itemMain->groups[0] != itemMain->groups[2])
        return false;

    auto start = findLastFunctionBefore(js, body->pos);
    if (!start || start->pos <= item->pos) return false;
    auto render = findRegex(js, R"(return ([A-Za-z_$][A-Za-z0-9_$]*)\.createElement\(([A-Za-z_$][A-Za-z0-9_$]*),)", start->pos);
    if (!render || render->pos < loading->pos || render->pos > nav->pos) return false;
    auto startMarker = js.substr(start->pos, start->length);

    auto const& react = render->groups[0];
    auto const& layout = nav->groups[1];
    auto const& tabComponent = nav->groups[2];
    auto const& selectedTab = nav->groups[3];
    auto const& tabs = nav->groups[4];
    auto const& selectHandler = select->groups[0];
    auto const& selectNarration = select->groups[1];
    auto const& itemReact = loading->groups[0];
    auto const& bodyContainer = body->groups[3];
    auto const& innerRef = body->groups[2];
    auto const& contentContainer = body->groups[4];
    auto const& contentTabs = body->groups[5];
    auto const& contentSelected = body->groups[6];
    auto const& contentTabList = body->groups[7];
    auto context = itemReact + ".createContext(null)";
    auto bodyReplacement = react + ".createElement(" + layout + ".Column,{wideSize:8,narrowSize:5,innerRef:" + innerRef
        + "}," + react + ".createElement(" + bodyContainer + ",{contentContainerRef:" + contentContainer
        + "},bedlinkOpen?" + react
        + ".createElement(bedlinkPage.SettingsCreatePanel,{close:()=>bedlinkShow(false),labels:bedlinkLabels,react:"
        + react + "}):" + react + ".createElement(" + contentTabs + ",{selectedTab:" + contentSelected + ",tabs:"
        + contentTabList + "})))";
    auto navReplacement = react + ".createElement(" + layout + ".Column,{wideSize:4,narrowSize:3}," + react
        + ".createElement(bedlinkSettingsContext.Provider,{value:{show:bedlinkShow,label:bedlinkLabels.create_room}},"
        + react + ".createElement(" + tabComponent + ",{selectedTab:bedlinkNavTab,tabs:" + tabs + "})))";
    auto const& list = listItem->groups[1];
    auto const& text = itemMain->groups[3];
    auto loadingCode = "bedlink&&" + itemReact + ".createElement(" + loading->groups[1]
        + ",{when:bedlinkMultiplayer}," + itemReact + ".createElement(" + list
        + ".ListItem,{value:bedlinkValue,selected:bedlinkActive,onSelect:()=>bedlink.show(true),"
        "narrationText:bedlinkLabel,inputLegend:bedlink.label,gamepadAlias:'settings-side-menu-item-bedlink-create-room'},"
        + itemReact + ".createElement(" + list + ".ItemCell,null),"
        + itemReact + ".createElement(" + list + ".ItemMain,null," + itemReact + ".createElement(" + text
        + ",{type:'body',overflowEllipsis:true},bedlink.label)))),";

    js.replace(body->pos, body->length, bodyReplacement);
    js.replace(nav->pos, nav->length, navReplacement);
    js.insert(render->pos,
        "const bedlinkNavTab=k((tab,open)=>open?'bedlink-create-room':tab,[],[" + selectedTab + ",Q(bedlinkOpen)]);");
    js.insert(start->pos + start->length,
        "const [bedlinkOpen,bedlinkShow]=" + react + ".useState(false);"
        "const bedlinkLabels=bedlinkPage.useLabels(" + react + ");");
    js.insert(loading->pos, loadingCode);
    js.replace(select->pos, select->length,
        "onSelect:value=>{if(bedlink)bedlink.show(false);" + selectHandler + "(value)},narrationText:" + selectNarration);
    js.insert(item->pos + item->length, settingsRowState(itemReact, item->groups[1], item->groups[2]));
    js.insert(item->pos, "const bedlinkSettingsContext=" + context + ";");
    if (injectScript) {
        auto currentStart = findUniqueLiteral(js, startMarker);
        if (!currentStart) return false;
        js.insert(*currentStart, pageScript + "\n");
    }
    return js.find("bedlinkPage.SettingsCreatePanel") != std::string::npos
        && js.find("bedlinkLabels.create_room") != std::string::npos;
}
} // namespace

InjectionResult injectPages(std::string source, std::string const& pageScript) {
    InjectionResult result{std::move(source)};
    if (pageScript.empty() || result.source.find("bedlinkSettingsContext") != std::string::npos
        || result.source.find("bedlinkPage.Panel") != std::string::npos) return result;
    auto            worldsSource = result.source;
    result.worlds = insertLobbyPage(worldsSource, pageScript);
    if (result.worlds) result.source = std::move(worldsSource);

    auto settingsSource = result.source;
    result.settings = insertSettingsPage(settingsSource, pageScript, !result.worlds);
    if (result.settings) result.source = std::move(settingsSource);
    return result;
}
} // namespace bedlink::ui::oreui
