#include "ship/config/Config.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <fstream>
#include <string>
#include <filesystem>
#include <unordered_map>
#include <any>
#include <spdlog/spdlog.h>
#include "ship/utils/StringHelper.h"
#include "ship/Context.h"

namespace fs = std::filesystem;

namespace Ship {
namespace {
std::string UniqueFileSuffix() {
    static std::atomic<uint64_t> counter{ 0 };
    const uint64_t tick = static_cast<uint64_t>(
        std::chrono::steady_clock::now().time_since_epoch().count());
    const uint64_t n = counter.fetch_add(1, std::memory_order_relaxed);
    return std::to_string(tick) + "." + std::to_string(n);
}

fs::path MakeUniqueSibling(const fs::path& target, const char* tag) {
    const fs::path parent = target.parent_path();
    const std::string name = target.filename().string();
    for (int i = 0; i < 256; ++i) {
        fs::path candidate = parent / (name + tag + UniqueFileSuffix());
        std::error_code ec;
        if (!fs::exists(candidate, ec) || ec) {
            return candidate;
        }
    }
    return {};
}

bool LooksLikeJsonObjectStart(const fs::path& path) {
    std::ifstream ifs(path, std::ios::binary);
    if (!ifs.is_open()) return false;
    char c = '\0';
    while (ifs.get(c)) {
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n') continue;
        return c == '{';
    }
    return false;
}

bool ParseJsonObjectFile(const fs::path& path, nlohmann::json* out) {
    if (!out) return false;
    std::error_code ec;
    if (!fs::exists(path, ec) || ec || !fs::is_regular_file(path, ec) || ec) {
        return false;
    }
    std::ifstream ifs(path, std::ios::binary);
    if (!ifs.is_open()) return false;
    try {
        nlohmann::json parsed = nlohmann::json::parse(ifs);
        if (!parsed.is_object()) return false;
        *out = std::move(parsed);
        return true;
    } catch (...) {
        return false;
    }
}

std::vector<fs::path> FindConfigBackups(const fs::path& configPath) {
    std::vector<fs::path> backups;
    const fs::path parent = configPath.parent_path();
    const std::string prefix = configPath.filename().string() + ".bak.";
    std::error_code ec;
    if (!fs::is_directory(parent, ec) || ec) return backups;
    for (fs::directory_iterator it(parent, ec), end; !ec && it != end; it.increment(ec)) {
        const std::string name = it->path().filename().string();
        if (name.rfind(prefix, 0) == 0) {
            backups.push_back(it->path());
        }
    }
    std::sort(backups.begin(), backups.end(), [](const fs::path& a, const fs::path& b) {
        return a.filename().string() > b.filename().string();
    });
    return backups;
}
} // namespace
Config::Config(std::string path) : mPath(std::move(path)), mIsNewInstance(false) {
    Reload();
}

Config::~Config() {
    SPDLOG_TRACE("destruct config");
}

std::string Config::FormatNestedKey(const std::string& key) {
    std::vector<std::string> dots = StringHelper::Split(key, ".");

    std::string tmp;
    if (dots.size() > 1) {
        for (const auto& dot : dots) {
            tmp += "/" + dot;
        }
    } else {
        tmp = "/" + dots[0];
    }

    return tmp;
}

nlohmann::json Config::Nested(const std::string& key) {
    std::vector<std::string> dots = StringHelper::Split(key, ".");
    if (!mFlattenedJson.is_object()) {
        return mFlattenedJson;
    }

    nlohmann::json gjson = mFlattenedJson.unflatten();

    if (dots.size() > 1) {
        for (auto& dot : dots) {
            if (dot == "*" || gjson.contains(dot)) {
                gjson = gjson[dot];
            }
        }
        return gjson;
    }

    return gjson[key];
}

std::string Config::GetString(const std::string& key, const std::string& defaultValue) {
    nlohmann::json n = Nested(key);
    if (n.is_string() && !n.get<std::string>().empty()) {
        return n;
    }

    return defaultValue;
}

float Config::GetFloat(const std::string& key, float defaultValue) {
    nlohmann::json n = Nested(key);
    if (n.is_number_float()) {
        return n;
    }

    return defaultValue;
}

bool Config::GetBool(const std::string& key, bool defaultValue) {
    nlohmann::json n = Nested(key);
    if (n.is_boolean()) {
        return n;
    }

    return defaultValue;
}

int32_t Config::GetInt(const std::string& key, int32_t defaultValue) {
    nlohmann::json n = Nested(key);
    if (n.is_number_integer()) {
        return n;
    }

    return defaultValue;
}

uint32_t Config::GetUInt(const std::string& key, uint32_t defaultValue) {
    nlohmann::json n = Nested(key);
    if (n.is_number_unsigned()) {
        return n;
    }

    return defaultValue;
}

bool Config::Contains(const std::string& key) {
    return !Nested(key).is_null();
}

void Config::SetString(const std::string& key, const std::string& value) {
    mFlattenedJson[FormatNestedKey(key)] = value;
}

void Config::SetFloat(const std::string& key, float value) {
    mFlattenedJson[FormatNestedKey(key)] = value;
}

void Config::SetBool(const std::string& key, bool value) {
    mFlattenedJson[FormatNestedKey(key)] = value;
}

void Config::SetInt(const std::string& key, int32_t value) {
    mFlattenedJson[FormatNestedKey(key)] = value;
}

void Config::SetUInt(const std::string& key, uint32_t value) {
    mFlattenedJson[FormatNestedKey(key)] = value;
}

void Config::Erase(const std::string& key) {
    mFlattenedJson.erase(FormatNestedKey(key));
}

void Config::SetBlock(const std::string& key, nlohmann::json block) {
    nlohmann::json gjson = mFlattenedJson.unflatten();
    if (key.find(".") != std::string::npos) {
        nlohmann::json* gjson2 = &gjson;
        std::vector<std::string> dots = StringHelper::Split(key, ".");
        if (dots.size() > 1) {
            size_t curDot = 0;
            for (auto& dot : dots) {
                if (curDot == dots.size() - 1) {
                    if (gjson2->contains(dot)) {
                        gjson2->at(dot) = block;
                        break;
                    } else {
                        gjson2->emplace(dot, block);
                        break;
                    }
                } else if (gjson2->contains(dot)) {
                    gjson2 = &gjson2->at(dot);
                    curDot++;
                }
            }
        }
    } else {
        gjson[key] = block;
    }
    mFlattenedJson = gjson.flatten();
    Save();
}

void Config::EraseBlock(const std::string& key) {
    nlohmann::json gjson = mFlattenedJson.unflatten();
    if (key.find(".") != std::string::npos) {
        nlohmann::json* gjson2 = &gjson;
        std::vector<std::string> dots = StringHelper::Split(key, ".");
        if (dots.size() > 1) {
            size_t curDot = 0;
            for (auto& dot : dots) {
                if (gjson2->contains(dot)) {
                    if (curDot == dots.size() - 1) {
                        gjson2->at(dot).clear();
                        gjson2->erase(dot);
                    } else {
                        gjson2 = &gjson2->at(dot);
                        curDot++;
                    }
                }
            }
        }
    } else {
        if (gjson.contains(key)) {
            gjson.erase(key);
        }
    }
    mFlattenedJson = gjson.flatten();
    Save();
}

void Config::Copy(const std::string& fromKey, const std::string& toKey) {
    auto nestedFromKey = FormatNestedKey(fromKey);
    auto nestedToKey = FormatNestedKey(toKey);
    if (mFlattenedJson.contains(nestedFromKey)) {
        mFlattenedJson[nestedToKey] = mFlattenedJson[nestedFromKey];
    }
}

void Config::Reload() {
    mNestedJson = nlohmann::json::object();
    mFlattenedJson = nlohmann::json::object();
    mIsNewInstance = true;
    if (mPath == "None") {
        return;
    }
    const fs::path configPath(mPath);
    std::error_code existsEc;
    const bool mainExists = fs::exists(configPath, existsEc) && !existsEc &&
                            fs::is_regular_file(configPath, existsEc) && !existsEc;
    if (mainExists) {
        std::ifstream ifs(configPath);
        try {
            nlohmann::json parsed = nlohmann::json::parse(ifs);
            if (parsed.is_object()) {
                mNestedJson = std::move(parsed);
                mFlattenedJson = mNestedJson.flatten();
                mIsNewInstance = false;
                return;
            }
            SPDLOG_ERROR("Config file {} is not a JSON object", mPath);
        } catch (const nlohmann::json::exception& e) {
            SPDLOG_ERROR("Failed to parse config file {}: {}", mPath, e.what());
        } catch (const std::exception& e) {
            SPDLOG_ERROR("Unexpected error loading config file {}: {}", mPath, e.what());
        }
    }

    /* Never rename/quarantine an existing primary that does not even look like
       a JSON object config (unknown user file): leave it and any backups
       untouched and use defaults in memory. */
    if (mainExists && !LooksLikeJsonObjectStart(configPath)) {
        SPDLOG_ERROR("Config path {} is not JSON-shaped; preserving it untouched", mPath);
        return;
    }

    /* Crash/failed-replacement recovery: the previous valid config is moved to
       a unique .bak.<suffix> before replacement.  Restore it only when it
       parses as a JSON object. */
    const std::vector<fs::path> backups = FindConfigBackups(configPath);
    for (const fs::path& backup : backups) {
        nlohmann::json parsed;
        if (!ParseJsonObjectFile(backup, &parsed)) {
            continue;
        }
        std::error_code ec;
        if (!mainExists) {
            fs::rename(backup, configPath, ec);
            if (!ec) {
                SPDLOG_WARN("Restored config backup \"{}\" to \"{}\"", backup.string(), mPath);
            }
        } else {
            /* Keep the unreadable primary (renamed, never deleted) and restore
               the valid backup so settings are not permanently lost. */
            fs::path quarantine = MakeUniqueSibling(configPath, ".invalid.");
            if (!quarantine.empty()) {
                fs::rename(configPath, quarantine, ec);
                if (!ec) {
                    std::error_code restoreEc;
                    fs::rename(backup, configPath, restoreEc);
                    if (restoreEc) {
                        SPDLOG_ERROR("Could not restore config backup \"{}\": {}", backup.string(),
                                     restoreEc.message());
                    } else {
                        SPDLOG_WARN("Restored config backup \"{}\"; preserved invalid config at \"{}\"",
                                    backup.string(), quarantine.string());
                    }
                }
            }
        }
        mNestedJson = std::move(parsed);
        mFlattenedJson = mNestedJson.flatten();
        mIsNewInstance = false;
        return;
    }
}

void Config::Save() {
    mNestedJson = mFlattenedJson.unflatten();
    const fs::path configPath(mPath);
    if (mPath == "None" || configPath.filename().empty()) {
        return;
    }
    const fs::path parent = configPath.parent_path();
    std::error_code ec;
    if (!parent.empty()) {
        fs::create_directories(parent, ec);
        if (!fs::is_directory(parent, ec)) {
            SPDLOG_ERROR("Could not create config directory \"{}\"", parent.string());
            return;
        }
    }
    if (fs::exists(configPath, ec) && !ec &&
        !fs::is_regular_file(configPath, ec)) {
        SPDLOG_ERROR("Config path \"{}\" is not a regular file; refusing to replace it", mPath);
        return;
    }
    const bool existingRegular = fs::exists(configPath, ec) && !ec;
    if (existingRegular) {
        /* Replace only a file that is itself a valid JSON object config.  An
           unreadable/foreign regular file is preserved byte-for-byte. */
        nlohmann::json existing;
        if (!ParseJsonObjectFile(configPath, &existing)) {
            SPDLOG_ERROR("Config path \"{}\" is not a valid JSON object; refusing to replace it", mPath);
            return;
        }
    }

    /* Never truncate a fixed temp sibling: pick a unique, newly created temp
       file next to the config. */
    const fs::path tempPath = MakeUniqueSibling(configPath, ".tmp.");
    if (tempPath.empty()) {
        SPDLOG_ERROR("Could not allocate a unique config temp path for \"{}\"", mPath);
        return;
    }
    {
        std::ofstream file(tempPath, std::ios::binary | std::ios::trunc);
        if (!file.is_open()) {
            SPDLOG_ERROR("Could not open \"{}\" to save config", tempPath.string());
            return;
        }
        file << mNestedJson.dump(4);
        file.flush();
        if (!file.good()) {
            SPDLOG_ERROR("Could not write \"{}\"; keeping the existing config", tempPath.string());
            file.close();
            fs::remove(tempPath, ec);
            return;
        }
        file.close();
        if (file.fail()) {
            SPDLOG_ERROR("Could not close \"{}\"; keeping the existing config", tempPath.string());
            fs::remove(tempPath, ec);
            return;
        }
    }

    /* Move the existing config to a unique backup, then promote the temp file.
       If the second rename fails, restore the backup so a valid config is
       never permanently removed. */
    fs::path backupPath;
    bool haveBackup = false;
    if (fs::exists(configPath, ec) && !ec) {
        backupPath = MakeUniqueSibling(configPath, ".bak.");
        if (backupPath.empty()) {
            SPDLOG_ERROR("Could not allocate a config backup path for \"{}\"", mPath);
            fs::remove(tempPath, ec);
            return;
        }
        fs::rename(configPath, backupPath, ec);
        if (ec) {
            SPDLOG_ERROR("Could not back up config \"{}\" to \"{}\": {}", mPath,
                         backupPath.string(), ec.message());
            fs::remove(tempPath, ec);
            return;
        }
        haveBackup = true;
    }
    fs::rename(tempPath, configPath, ec);
    if (ec) {
        SPDLOG_ERROR("Could not replace config \"{}\": {}", mPath, ec.message());
        if (haveBackup) {
            std::error_code restoreEc;
            fs::rename(backupPath, configPath, restoreEc);
            if (restoreEc) {
                SPDLOG_ERROR("Could not restore config backup \"{}\": {}",
                             backupPath.string(), restoreEc.message());
            }
        }
        std::error_code removeEc;
        fs::remove(tempPath, removeEc);
        return;
    }
    if (haveBackup) {
        std::error_code removeEc;
        fs::remove(backupPath, removeEc);
    }
}

template <typename T> std::vector<T> Config::GetArray(const std::string& key) {
    if (nlohmann::json tmp = Nested(key); tmp.is_array()) {
        return tmp.get<std::vector<T>>();
    }
    return std::vector<T>();
};

template <typename T> void Config::SetArray(const std::string& key, std::vector<T> array) {
    mFlattenedJson[FormatNestedKey(key)] = nlohmann::json(array);
}

nlohmann::json Config::GetNestedJson() {
    return mNestedJson;
}

bool Config::RegisterVersionUpdater(std::shared_ptr<ConfigVersionUpdater> versionUpdater) {
    auto [_, emplaced] = mVersionUpdaters.emplace(versionUpdater->GetVersion(), versionUpdater);
    return emplaced;
}

void Config::RunVersionUpdates() {
    for (auto [_, versionUpdater] : mVersionUpdaters) {
        uint32_t version = GetUInt("ConfigVersion", 0);
        if (version < versionUpdater->GetVersion()) {
            versionUpdater->Update(this);
            SetUInt("ConfigVersion", versionUpdater->GetVersion());
        }
    }
    Save();
}

ConfigVersionUpdater::ConfigVersionUpdater(uint32_t toVersion) : mVersion(toVersion) {
}

uint32_t ConfigVersionUpdater::GetVersion() {
    return mVersion;
}

} // namespace Ship
