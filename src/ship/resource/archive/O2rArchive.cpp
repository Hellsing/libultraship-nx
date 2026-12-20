#include "ship/resource/archive/O2rArchive.h"

#include "ship/Context.h"
#include "ship/window/Window.h"
#include "spdlog/spdlog.h"
#include <unordered_map>

namespace Ship {
O2rArchive::O2rArchive(const std::string& archivePath) : Archive(archivePath) {
    mZipArchive = nullptr;
}

O2rArchive::~O2rArchive() {
    SPDLOG_TRACE("destruct o2rarchive: {}", GetPath());
    Close();
}

zip_t* O2rArchive::GetZipHandle() {
    std::lock_guard<std::mutex> lock(mPoolMutex);
    if (!mZipArchivePool.empty()) {
        zip_t* handle = mZipArchivePool.back();
        mZipArchivePool.pop_back();
        return handle;
    }
    int error = 0;
    return zip_open(GetPath().c_str(), ZIP_RDONLY | ZIP_CHECKCONS, &error);
}

void O2rArchive::ReleaseZipHandle(zip_t* handle) {
    if (handle == nullptr) {
        return;
    }

    std::lock_guard<std::mutex> lock(mPoolMutex);
    mZipArchivePool.push_back(handle);
}

std::shared_ptr<File> O2rArchive::LoadFile(uint64_t hash) {
    const std::string& filePath =
        *Context::GetRawInstance()->GetResourceManager()->GetArchiveManager()->HashToString(hash);
    return LoadFile(filePath);
}

std::shared_ptr<File> O2rArchive::LoadFile(const std::string& filePath) {
    zip_t* zipArchive = GetZipHandle();
    if (zipArchive == nullptr) {
        SPDLOG_TRACE("Failed to open file {} from zip archive {}. Archive not open.", filePath, GetPath());
        return nullptr;
    }

    auto zipEntryIndex = zip_name_locate(zipArchive, filePath.c_str(), 0);
    if (zipEntryIndex < 0) {
        SPDLOG_TRACE("Failed to find file {} in zip archive  {}.", filePath, GetPath());
        ReleaseZipHandle(zipArchive);
        return nullptr;
    }

    struct zip_stat zipEntryStat;
    zip_stat_init(&zipEntryStat);
    if (zip_stat_index(zipArchive, zipEntryIndex, 0, &zipEntryStat) != 0) {
        SPDLOG_TRACE("Failed to get entry information for file {} in zip archive  {}.", filePath, GetPath());
        ReleaseZipHandle(zipArchive);
        return nullptr;
    }

    // Filesize 0, no logging needed
    if (zipEntryStat.size == 0) {
        SPDLOG_TRACE("Failed to load file {}; filesize 0", filePath, GetPath());
        ReleaseZipHandle(zipArchive);
        return nullptr;
    }

    struct zip_file* zipEntryFile = zip_fopen_index(zipArchive, zipEntryIndex, 0);
    if (!zipEntryFile) {
        SPDLOG_TRACE("Failed to open file {} in zip archive  {}.", filePath, GetPath());
        ReleaseZipHandle(zipArchive);
        return nullptr;
    }

    auto fileToLoad = std::make_shared<File>();
    fileToLoad->Buffer = std::make_shared<std::vector<char>>(zipEntryStat.size);

    if (zip_fread(zipEntryFile, fileToLoad->Buffer->data(), zipEntryStat.size) < 0) {
        SPDLOG_TRACE("Error reading file {} in zip archive  {}.", filePath, GetPath());
    }

    if (zip_fclose(zipEntryFile) != 0) {
        SPDLOG_TRACE("Error closing file {} in zip archive  {}.", filePath, GetPath());
    }

    ReleaseZipHandle(zipArchive);

    fileToLoad->IsLoaded = true;

    return fileToLoad;
}

bool O2rArchive::Open() {
    if (mZipArchive != nullptr) {
        return true;
    }
    int error = 0;
    /* Read-only open: loading/scanning an archive must never create or modify
       a file on disk.  ZIP_CHECKCONS validates the central directory/EOCD. */
    mZipArchive = zip_open(GetPath().c_str(), ZIP_RDONLY | ZIP_CHECKCONS, &error);
    if (mZipArchive == nullptr) {
        SPDLOG_ERROR("Failed to load zip file \"{}\" (libzip error {})", GetPath(), error);
        return false;
    }

    const auto zipNumEntries = zip_get_num_entries(mZipArchive, 0);
    if (zipNumEntries < 0) {
        SPDLOG_ERROR("Failed to enumerate zip file \"{}\"", GetPath());
        zip_discard(mZipArchive);
        mZipArchive = nullptr;
        return false;
    }
    for (zip_int64_t i = 0; i < zipNumEntries; i++) {
        const char* zipEntryName = zip_get_name(mZipArchive, i, 0);
        if (zipEntryName == nullptr || zipEntryName[0] == '\0') {
            continue;
        }
        const size_t nameLen = strlen(zipEntryName);
        // It is possible for directories to have entries in a zip
        // file, we don't want those indexed as files in the archive
        if (nameLen == 0 || zipEntryName[nameLen - 1] == '/') {
            continue;
        }

        IndexFile(zipEntryName);
    }

    return true;
}

bool O2rArchive::Close() {
    bool success = true;

    if (mZipArchive != nullptr) {
        if (zip_close(mZipArchive) == -1) {
            SPDLOG_ERROR("Failed to close zip file \"{}\"; discarding handle", GetPath());
            zip_discard(mZipArchive);
            success = false;
        }
        mZipArchive = nullptr;
    }

    std::lock_guard<std::mutex> lock(mPoolMutex);
    for (auto* handle : mZipArchivePool) {
        if (zip_close(handle) == -1) {
            SPDLOG_ERROR("Failed to close pooled zip file \"{}\"; discarding handle", GetPath());
            zip_discard(handle);
            success = false;
        }
    }
    mZipArchivePool.clear();

    return success;
}

bool O2rArchive::WriteFiles(
    const std::vector<std::pair<std::string, std::vector<uint8_t>>>& files) {
    /* Close every read handle before rewriting the container so no SDK handle
       can pin/interfere with the file on Switch/FAT or POSIX. */
    Close();

    int error = 0;
    zip_t* writer = zip_open(GetPath().c_str(), ZIP_CREATE, &error);
    if (writer == nullptr) {
        SPDLOG_ERROR("Cannot write to zip \"{}\": open failed (libzip error {})", GetPath(), error);
        Open();
        return false;
    }

    for (const auto& [filePath, data] : files) {
        if (filePath.empty()) {
            SPDLOG_ERROR("Cannot write empty entry name to zip \"{}\"", GetPath());
            zip_discard(writer);
            Open();
            return false;
        }
        zip_source_t* source = zip_source_buffer(writer, data.data(), data.size(), 0);
        if (source == nullptr) {
            SPDLOG_ERROR("Failed to create zip source for file \"{}\"", filePath);
            zip_discard(writer);
            Open();
            return false;
        }
        if (zip_file_add(writer, filePath.c_str(), source, ZIP_FL_ENC_UTF_8 | ZIP_FL_OVERWRITE) < 0) {
            SPDLOG_ERROR("Failed to add file \"{}\" to ZIP", filePath);
            zip_source_free(source);
            zip_discard(writer);
            Open();
            return false;
        }
    }

    /* One libzip transaction for the whole bulk; no per-entry close/reopen. */
    if (zip_close(writer) < 0) {
        zip_error_t* zipError = zip_get_error(writer);
        SPDLOG_ERROR("Failed to save changes to zip archive \"{}\": {} ({})", GetPath(),
                     zip_error_strerror(zipError), zip_error_code_zip(zipError));
        zip_discard(writer);
        Open();
        return false;
    }

    if (!Open()) {
        SPDLOG_ERROR("Failed to reopen zip file \"{}\" after writing", GetPath());
        return false;
    }
    for (const auto& [filePath, data] : files) {
        (void)data;
        IndexFile(filePath);
        SPDLOG_INFO("Successfully wrote file: {}", filePath);
    }
    return true;
}

bool O2rArchive::WriteFile(const std::string& filePath, const std::vector<uint8_t>& data) {
    std::vector<std::pair<std::string, std::vector<uint8_t>>> files;
    files.emplace_back(filePath, data);
    return WriteFiles(files);
}

} // namespace Ship
