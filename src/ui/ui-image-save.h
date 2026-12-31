#pragma once

#include <algorithm>
#include <cerrno>
#include <filesystem>
#include <string>
#include <fcntl.h>
#include <sys/stat.h>
#ifdef _WIN32
#include <io.h>
#else
#include <unistd.h>
#endif

inline std::string SaveDownloadedImage(const std::string& directory, const std::string& filename,
                                       const void* data, size_t size) {
    namespace fs = std::filesystem;
    if (filename.empty() || filename == "." || filename == ".." ||
        filename.find_first_of("/\\:") != std::string::npos || filename.find('\0') != std::string::npos) {
        return {};
    }
    const fs::path folder(std::u8string(directory.begin(), directory.end()));
    const fs::path name(std::u8string(filename.begin(), filename.end()));
    for (unsigned index = 0; ; ++index) {
        fs::path path = folder / name;
        if (index) {
            path = folder / name.stem();
            path += "_" + std::to_string(index);
            path += name.extension();
        }
        // Reserve the name atomically, even when two inspectors download at once.
#ifdef _WIN32
        int fd = _wopen(path.c_str(), _O_WRONLY | _O_CREAT | _O_EXCL | _O_BINARY, _S_IREAD | _S_IWRITE);
#else
        int fd = open(path.c_str(), O_WRONLY | O_CREAT | O_EXCL, 0666);
#endif
        if (fd < 0) {
            if (errno == EEXIST) {
                continue;
            }
            return {};
        }
        const auto* bytes = static_cast<const char*>(data);
        size_t written = 0;
        while (written < size) {
            unsigned chunk = static_cast<unsigned>(std::min<size_t>(size - written, 16 * 1024 * 1024));
#ifdef _WIN32
            auto count = _write(fd, bytes + written, chunk);
#else
            auto count = write(fd, bytes + written, chunk);
#endif
            if (count <= 0) {
                break;
            }
            written += count;
        }
#ifdef _WIN32
        int result = _close(fd);
#else
        int result = close(fd);
#endif
        if (written != size || result != 0) {
            std::error_code ignored;
            fs::remove(path, ignored);
            return {};
        }
        auto utf8 = path.u8string();
        return std::string(utf8.begin(), utf8.end());
    }
}
