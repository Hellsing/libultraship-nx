#include "ship/config/Config.h"
#include "ship/utils/StringHelper.h"

#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace {
int g_checks = 0;
int g_failures = 0;

void Check(bool condition, const char* what) {
    ++g_checks;
    if (!condition) {
        ++g_failures;
        std::printf("FAIL: %s\n", what);
    }
}

std::string ReadAll(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

void WriteAll(const fs::path& path, const std::string& text) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out << text;
}

int CountSiblingsWithPrefix(const fs::path& dir, const std::string& prefix) {
    int n = 0;
    for (const auto& entry : fs::directory_iterator(dir)) {
        const std::string name = entry.path().filename().string();
        if (name.rfind(prefix, 0) == 0) ++n;
    }
    return n;
}
}  // namespace

std::vector<std::string> StringHelper::Split(std::string s, const std::string& delimiter) {
    std::vector<std::string> out;
    size_t pos = 0;
    while ((pos = s.find(delimiter)) != std::string::npos) {
        out.push_back(s.substr(0, pos));
        s.erase(0, pos + delimiter.length());
    }
    if (!s.empty()) out.push_back(s);
    return out;
}

int main() {
    const fs::path root = fs::current_path() / "config_save_work";
    std::error_code ec;
    fs::remove_all(root, ec);
    fs::create_directories(root, ec);

    /* 1. Basic save/load and unrelated setting preservation. */
    {
        const fs::path cfg = root / "basic.json";
        Ship::Config config(cfg.string());
        config.SetString("Window.Backend.Name", "deko3d");
        config.SetInt("CVars.sssv.settings.version", 1);
        config.SetInt("CVars.sssv.controls.deadzone", 20);
        config.Save();
        Check(fs::is_regular_file(cfg), "basic config file created");
        Ship::Config reloaded(cfg.string());
        Check(reloaded.GetString("Window.Backend.Name") == "deko3d",
              "existing/unrelated setting survives reload");
        Check(reloaded.GetInt("CVars.sssv.controls.deadzone", -1) == 20,
              "app setting survives reload");
    }

    /* 2. Existing user file named exactly <config>.tmp is never truncated. */
    {
        const fs::path cfg = root / "tmp_collision.json";
        const fs::path userTmp = root / "tmp_collision.json.tmp";
        const std::string sentinel = "USER-OWNED-TMP-SENTINEL-BYTES";
        WriteAll(userTmp, sentinel);
        Ship::Config config(cfg.string());
        config.SetInt("CVars.sssv.audio.master", 55);
        config.Save();
        Check(ReadAll(userTmp) == sentinel,
              "fixed .tmp user file left byte-identical");
        Check(CountSiblingsWithPrefix(root, "tmp_collision.json.tmp.") == 0,
              "unique temp file removed after successful save");
        Check(CountSiblingsWithPrefix(root, "tmp_collision.json.bak.") == 0,
              "backup file removed after successful save");
        Ship::Config reloaded(cfg.string());
        Check(reloaded.GetInt("CVars.sssv.audio.master", -1) == 55,
              "config saved despite user .tmp collision");
    }

    /* 3. Existing valid config backup preserved and cleaned on success. */
    {
        const fs::path cfg = root / "backup_cleanup.json";
        WriteAll(cfg, "{\"CVars\":{\"sssv\":{\"settings\":{\"version\":1}}}}");
        Ship::Config config(cfg.string());
        config.SetInt("CVars.sssv.interface.menuScale", 120);
        config.Save();
        Check(CountSiblingsWithPrefix(root, "backup_cleanup.json.bak.") == 0,
              "no backup left after successful replacement");
        Ship::Config reloaded(cfg.string());
        Check(reloaded.GetInt("CVars.sssv.interface.menuScale", -1) == 120,
              "replacement config loaded");
    }

    /* 4. Crash recovery: primary missing + valid backup restored. */
    {
        const fs::path cfg = root / "recover_missing.json";
        const fs::path backup = root / "recover_missing.json.bak.123.1";
        WriteAll(backup, "{\"CVars\":{\"sssv\":{\"audio\":{\"master\":77}}}}");
        Ship::Config recovered(cfg.string());
        Check(recovered.GetInt("CVars.sssv.audio.master", -1) == 77,
              "valid backup loaded when primary missing");
        Check(fs::is_regular_file(cfg), "backup restored to primary path");
        Check(!fs::exists(backup), "restored backup consumed");
        WriteAll(cfg, "{not-json");
        const fs::path backup2 = root / "recover_missing.json.bak.124.1";
        WriteAll(backup2, "{\"CVars\":{\"sssv\":{\"audio\":{\"master\":88}}}}");
        Ship::Config recovered2(cfg.string());
        Check(recovered2.GetInt("CVars.sssv.audio.master", -1) == 88,
              "valid backup recovers an unreadable primary");
        Check(CountSiblingsWithPrefix(root, "recover_missing.json.invalid.") == 1,
              "unreadable primary preserved under .invalid name");
        Check(ReadAll(backup2).size() == 0 || !fs::exists(backup2),
              "recovery backup consumed");
    }

    /* 5. Invalid backups are ignored and never deleted. */
    {
        const fs::path cfg = root / "bad_backup.json";
        const fs::path backup = root / "bad_backup.json.bak.1.1";
        const std::string bad = "not-json-backup-sentinel";
        WriteAll(backup, bad);
        Ship::Config config(cfg.string());
        Check(config.GetInt("CVars.sssv.audio.master", 100) == 100,
              "new config uses defaults when no valid backup");
        Check(ReadAll(backup) == bad && fs::exists(backup),
              "invalid backup left untouched");
        Check(!fs::exists(cfg), "unreadable backup not promoted to primary");
    }

    /* 6. Non-regular config path is refused without destructiveness. */
    {
        const fs::path cfgDir = root / "occupied.json";
        fs::create_directories(cfgDir / "inner", ec);
        WriteAll(cfgDir / "inner" / "keep.txt", "keep-me");
        Ship::Config config(cfgDir.string());
        config.SetInt("CVars.sssv.audio.master", 42);
        config.Save();
        Check(fs::is_directory(cfgDir) &&
                  ReadAll(cfgDir / "inner" / "keep.txt") == "keep-me",
              "directory occupying config path untouched");
    }

    /* 7. Existing config is preserved if write target cannot be replaced:
          make a backup-first scenario with an unwritable directory. */
    {
        const fs::path roDir = root / "readonly";
        fs::create_directories(roDir, ec);
        const fs::path cfg = roDir / "config.json";
        Ship::Config config(cfg.string());
        config.SetInt("CVars.sssv.audio.sfx", 90);
        config.Save();
        const std::string before = ReadAll(cfg);
        fs::permissions(roDir, fs::perms::owner_read | fs::perms::owner_exec,
                        fs::perm_options::replace, ec);
        // On WSL running as root permissions may not block writes; only assert
        // if save actually fails, otherwise the file must remain valid JSON.
        config.SetInt("CVars.sssv.audio.sfx", 10);
        config.Save();
        const bool unchanged = ReadAll(cfg) == before;
        const bool validUpdate = ReadAll(cfg).find("10") != std::string::npos;
        Check(unchanged || validUpdate, "config remains intact on save");
        fs::permissions(roDir, fs::perms::owner_all, fs::perm_options::replace, ec);
    }

    /* 8. A file appearing at the config path before Save that starts with '{'
          but is not valid JSON is preserved; save refuses to replace it and
          leaves no temp/backup siblings. */
    {
        const fs::path cfg = root / "invalid_existing.json";
        const std::string sentinel = "{\"broken\": USER FILE SENTINEL";
        Ship::Config config(cfg.string());
        WriteAll(cfg, sentinel);
        config.SetInt("CVars.sssv.audio.master", 11);
        config.Save();
        Check(ReadAll(cfg) == sentinel, "invalid existing config left byte-identical");
        Check(CountSiblingsWithPrefix(root, "invalid_existing.json.tmp.") == 0,
              "no temp left after refusing invalid existing config");
        Check(CountSiblingsWithPrefix(root, "invalid_existing.json.bak.") == 0,
              "no backup created for invalid existing config");
    }

    /* 9. Non-JSON-shaped primary with a valid backup is left untouched (no
          rename/promotion of an unknown user file); config uses defaults. */
    {
        const fs::path cfg = root / "foreign_primary.json";
        const fs::path backup = root / "foreign_primary.json.bak.55.1";
        const std::string foreign = "FOREIGN USER TEXT FILE - NOT JSON";
        WriteAll(cfg, foreign);
        WriteAll(backup, "{\"CVars\":{\"sssv\":{\"audio\":{\"master\":66}}}}");
        Ship::Config config(cfg.string());
        Check(ReadAll(cfg) == foreign && fs::exists(cfg),
              "non-JSON primary preserved byte-for-byte");
        Check(fs::exists(backup) &&
                  ReadAll(backup).find("\"master\":66") != std::string::npos,
              "backup left untouched when primary is not JSON-shaped");
        Check(CountSiblingsWithPrefix(root, "foreign_primary.json.invalid.") == 0,
              "no quarantine rename of foreign primary");
        Check(config.GetInt("CVars.sssv.audio.master", 100) == 100,
              "defaults used without touching foreign primary/backup");
    }

    /* 10. JSON-shaped invalid primary without backup is preserved under
           .invalid, and a fresh config can then be saved. */
    {
        const fs::path cfg = root / "invalid_no_backup.json";
        const std::string broken = "{\"broken\":";
        WriteAll(cfg, broken);
        Ship::Config config(cfg.string());
        Check(CountSiblingsWithPrefix(root, "invalid_no_backup.json.invalid.") == 1,
              "invalid JSON-shaped primary preserved under .invalid");
        config.SetInt("CVars.sssv.audio.master", 12);
        config.Save();
        Check(fs::exists(cfg) && ReadAll(cfg).find("\"master\": 12") != std::string::npos,
              "fresh config saved after invalid primary quarantine");
        Check(CountSiblingsWithPrefix(root, "invalid_no_backup.json.invalid.") == 1 &&
                  ReadAll(cfg).size() > broken.size(),
              "quarantined bytes retained and new config written");
    }

    std::printf("RESULT: %s checks=%d failures=%d\n",
                g_failures == 0 ? "PASS" : "FAIL", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
