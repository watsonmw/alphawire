#pragma once

#include "aw/aw-control.h"
#include <SDL3/SDL_filesystem.h>
#include <SDL3/SDL_time.h>

#include <cerrno>
#include <cstdio>
#include <deque>
#ifdef _WIN32
#include <filesystem>
#endif
#include <mutex>
#include <string>
#include <vector>

inline std::string CaptureTimestamp() {
    SDL_Time now{};
    SDL_DateTime dt{};
    SDL_GetCurrentTime(&now);
    SDL_TimeToDateTime(now, &dt, true);
    char stamp[64];
    std::snprintf(stamp, sizeof(stamp), "%04d-%02d-%02d_%02d-%02d-%02d",
                  dt.year, dt.month, dt.day, dt.hour, dt.minute, dt.second);
    return stamp;
}

struct CaptureTarget {
    std::string stamp;
    std::string directory{};
    int digits = 4;

    std::string Folder() const {
        return directory + "/" + stamp;
    }
};

// One entry per stable device locator, retained across disconnects. Only the
// camera worker touches the transfer queue. The UI shares settings and status.
struct CameraCaptures {
    std::mutex mutex;
    char name[64]{};
    std::string directory;
    bool automatic = true;
    bool manual = false;
    std::string lastSaved;
    const char* error = nullptr;

    CameraCaptures(size_t index, const std::string& startup) {
        std::snprintf(name, sizeof(name), "Camera%02zu", index);
        batches.push_back({{startup}});
    }

    // The camera exposes a FIFO, not a shutter ID. Freeze the number of files
    // already waiting before assigning future files to the new press.
    void StartBatch(const CaptureTarget& target, int pending) {
        // Keep the same per-camera file counter throughout a timed run.
        if (!target.directory.empty() && batches.back().target.stamp == target.stamp) {
            return;
        }
        if (!retry.empty()) {
            ++pending;
        }
        for (const auto& batch : batches) {
            pending -= batch.remaining;
        }
        if (pending > 0) {
            batches.back().remaining = pending;
        } else {
            batches.pop_back();
        }
        batches.push_back({target});
    }

    static bool ValidName(const std::string& value) {
        return value.find_first_of("\\/:*?\"<>|") == std::string::npos &&
               value.find_first_not_of(" .") != std::string::npos;
    }

    enum class Transfer { Idle, Saved, Disconnected };

    // Transfer at most one file per pass so shutter commands get priority.
    // Only call after a successful full property refresh.
    Transfer Download(AwControl& aw, int pending) {
        std::string root, prefix;
        {
            std::lock_guard lock(mutex);
            if (!pending && retry.empty()) {
                manual = false;
                return Transfer::Idle;
            }
            if (!automatic && !manual && retry.empty()) {
                return Transfer::Idle;
            }
            const auto& target = batches.front().target;
            root = target.directory.empty() ? directory : target.directory;
            prefix = name;
        }
        if (!ValidName(prefix)) return Error("Set a valid camera name");
        auto& batch = batches.front();
        std::string folder = root + "/" + batch.target.stamp;
        if (root.empty() || !SDL_CreateDirectory(folder.c_str())) {
            return Error("Cannot create capture directory");
        }

        MMemIO file{};
        if (retry.empty()) {
            AwPtpCapturedImageInfo info{};
            AwResult result = AwControl_GetCapturedImage(&aw, &file, &info);
            std::string original(info.filename.str ? info.filename.str : "", info.filename.size);
            MStrFree(aw.allocator, info.filename);
            if (result.code != AW_RESULT_OK || !file.size) {
                MMemFree(&file);
                if (result.code == AW_RESULT_CONNECTION_CLOSED || result.code == AW_RESULT_TRANSPORT_ERROR ||
                    result.code == AW_RESULT_TIMEOUT) {
                    return Transfer::Disconnected;
                }
                return Error("Download failed - retrying");
            }
            auto dot = original.rfind('.');
            extension = dot == std::string::npos ? "" : original.substr(dot + 1);
            if (extension.empty() || extension.size() > 12 ||
                extension.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789") != std::string::npos) {
                extension = "bin";
            }
        }
        const auto* data = retry.empty() ? static_cast<const u8*>(file.mem) : retry.data();
        size_t size = retry.empty() ? file.size : retry.size();
        std::string filename;
        bool saved = WriteFile(batch, folder, prefix, data, size, filename);
        // Reading consumes the camera's copy in the transfer queue. Keep it
        // until the destination is writable, even if the camera reconnects.
        if (!saved && retry.empty()) {
            retry.assign(data, data + size);
        }
        MMemFree(&file);
        if (!saved) {
            return Error("Save failed - check capture directory");
        }

        std::vector<u8>().swap(retry);
        ++batch.next;
        if (batch.remaining && --batch.remaining == 0) {
            batches.pop_front();
        }
        std::lock_guard lock(mutex);
        lastSaved = filename;
        error = nullptr;
        return Transfer::Saved;
    }

private:
    struct Batch {
        CaptureTarget target;
        int remaining = 0;
        unsigned next = 1;
    };
    std::deque<Batch> batches;
    std::vector<u8> retry;
    std::string extension;

    bool WriteFile(Batch& batch, const std::string& folder, const std::string& prefix,
                   const u8* data, size_t size, std::string& filename) {
        for (;;) {
            char suffix[32];
            std::snprintf(suffix, sizeof(suffix), "_%0*u.", batch.target.digits, batch.next);
            filename = prefix + suffix + extension;
            std::string path = folder + "/" + filename;
            // Exclusive creation also protects against duplicate camera names.
#ifdef _WIN32
            const std::filesystem::path nativePath(std::u8string(path.begin(), path.end()));
            FILE* out = _wfopen(nativePath.c_str(), L"wbx");
#else
            FILE* out = std::fopen(path.c_str(), "wbx");
#endif
            if (!out) {
                if (errno != EEXIST) return false;
                ++batch.next;
                continue;
            }
            bool saved = std::fwrite(data, 1, size, out) == size;
            if (std::fclose(out) != 0) saved = false;
            if (!saved) SDL_RemovePath(path.c_str());
            return saved;
        }
    }

    Transfer Error(const char* message) {
        std::lock_guard lock(mutex);
        error = message;
        return Transfer::Idle;
    }
};
