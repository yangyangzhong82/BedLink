#include "I18n.h"
#include "ll/api/memory/Hook.h"
#include "ll/api/service/TargetedBedrock.h"
#include "mc/client/game/MinecraftGame.h"
#include "mc/locale/I18n.h"
#include "mc/locale/Localization.h"
#include "mod/Global.h"
#include <filesystem>
#include <fmt/std.h>
#include <fstream>
#include <nlohmann/json.hpp>
#include <vector>

namespace bedlink {

namespace {
std::atomic_bool gameLanguageKnown{false};

LL_TYPE_INSTANCE_HOOK(
    GameLanguageHook,
    ll::memory::HookPriority::Normal,
    MinecraftGame,
    &MinecraftGame::$onLanguageChanged,
    void,
    std::string const& code,
    bool languageSystemInitializing
) {
    origin(code, languageSystemInitializing);
    gameLanguageKnown.store(false);
    initializeGameLanguage();
}
} // namespace

void enableGameLanguage() {
    GameLanguageHook::hook();
    if (ll::service::getClientInstance()) initializeGameLanguage();
}

void initializeGameLanguage() {
    if (gameLanguageKnown.load()) return;
    I18n::getInstance().useGameLanguage(::getI18n().getCurrentLanguage()->getFullLanguageCode());
    gameLanguageKnown.store(true);
}

void disableGameLanguage() {
    GameLanguageHook::unhook();
    gameLanguageKnown.store(false);
}

I18n& I18n::getInstance() {
    static I18n instance;
    return instance;
}

bool I18n::load(const std::filesystem::path& langDir, const std::string& defaultLang) {
    mDefaultLang = defaultLang;
    mFallbackLang = &mDefaultLang;
    mCurrentLang.store(mFallbackLang);

    namespace fs = std::filesystem;
    if (!fs::exists(langDir)) {
        fs::create_directories(langDir);
        return false;
    }

    std::vector<std::string> loadedLanguages;
    for (const auto& entry : fs::directory_iterator(langDir)) {
        if (entry.path().extension() == ".json") {
            std::string lang = fmt::format("{}", entry.path().stem());
            if (loadLanguageFile(entry.path(), lang)) {
                loadedLanguages.push_back(lang);
            }
        }
    }
    for (const auto& lang : loadedLanguages) {
        logger.info(get("i18n.loaded", lang));
    }
    return !loadedLanguages.empty();
}

bool I18n::loadLanguageFile(const std::filesystem::path& path, const std::string& lang) {
    std::ifstream file(path);
    if (!file.is_open()) return false;

    try {
        nlohmann::json json;
        file >> json;

        for (const auto& [key, value] : json.items()) {
            if (value.is_string()) {
                mTranslations[lang][key] = value.get<std::string>();
            }
        }
        return true;
    } catch (const std::exception& e) {
        logger.error(get("i18n.load_error", path, e.what()));
        return false;
    }
}

void I18n::setFallbackLanguage(const std::string& lang) {
    auto it = mTranslations.find(lang);
    if (it == mTranslations.end()) {
        logger.warn(get("i18n.lang_not_found", lang, mDefaultLang));
    }
    mFallbackLang = it == mTranslations.end() ? &mDefaultLang : &it->first;
    mCurrentLang.store(mFallbackLang);
}

void I18n::useGameLanguage(const std::string& lang) {
    auto it = mTranslations.find(lang);
    if (it == mTranslations.end() && lang == "en_GB") it = mTranslations.find("en_US");
    mCurrentLang.store(it == mTranslations.end() ? mFallbackLang : &it->first);
}

const std::string& I18n::getLanguage() const { return *mCurrentLang.load(); }

std::string_view I18n::get(std::string_view key) const { return getForLanguage(key, getLanguage()); }

std::string_view I18n::getForLanguage(std::string_view key, const std::string& lang) const {
    if (auto langIt = mTranslations.find(lang); langIt != mTranslations.end()) {
        if (auto keyIt = langIt->second.find(key); keyIt != langIt->second.end()) {
            return keyIt->second;
        }
    }
    if (lang != mDefaultLang) {
        if (auto langIt = mTranslations.find(mDefaultLang); langIt != mTranslations.end()) {
            if (auto keyIt = langIt->second.find(key); keyIt != langIt->second.end()) {
                return keyIt->second;
            }
        }
    }
    return key;
}

} // namespace bedlink
