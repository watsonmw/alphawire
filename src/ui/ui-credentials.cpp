#include "ui-credentials.h"
#include <SDL3/SDL_filesystem.h>
#include <SDL3/SDL_iostream.h>

static std::string LoginPath(const std::string& key) {
    char* directory = SDL_GetPrefPath("AlphaWire", "SSH");
    if (!directory) {
        return {};
    }
    std::string path(directory);
    SDL_free(directory);

    // Discovery supplies the identifier. Keep path separators out of filenames.
    constexpr char hex[] = "0123456789abcdef";
    for (unsigned char c : key) {
        path += hex[c >> 4];
        path += hex[c & 15];
    }
    return path + ".txt";
}

std::string LoadCameraLogin(const std::string& key) {
    auto path = LoginPath(key);
    size_t size = 0;
    auto data = static_cast<char*>(SDL_LoadFile(path.c_str(), &size));
    if (!data) {
        return {};
    }
    std::string login(data, size);
    SDL_free(data);
    return login;
}

bool SaveCameraLogin(const std::string& key, const std::string& value) {
    auto path = LoginPath(key);
    return !path.empty() && SDL_SaveFile(path.c_str(), value.data(), value.size());
}
