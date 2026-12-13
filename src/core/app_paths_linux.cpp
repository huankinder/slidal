#include "core/app_paths.h"

#include <cerrno>
#include <cstdlib>
#include <pwd.h>
#include <unistd.h>
#include <vector>

namespace slidal
{
namespace
{

std::filesystem::path absolute_env_path(const char *name)
{
    if (const char *value = std::getenv(name)) {
        std::filesystem::path path{value};
        if (path.is_absolute())
            return path;
    }
    return {};
}

std::filesystem::path home_directory()
{
    auto home = absolute_env_path("HOME");
    if (!home.empty())
        return home;

    const auto uid = getuid();
    std::vector<char> buffer(1024);
    passwd entry{};
    passwd *result = nullptr;
    int status;
    do {
        status = getpwuid_r(uid, &entry, buffer.data(), buffer.size(), &result);
        if (status == ERANGE)
            buffer.resize(buffer.size() * 2);
    } while (status == ERANGE);

    if (status == 0 && result && entry.pw_dir) {
        home = entry.pw_dir;
        if (home.is_absolute())
            return home;
    }
    return {};
}

std::filesystem::path app_path(const char *variable, const char *home_subdirectory,
                               const char *name)
{
    auto base = absolute_env_path(variable);
    if (base.empty()) {
        const auto home = home_directory();
        if (home.empty())
            return {};
        base = home / home_subdirectory;
    }
    return base / "slidal" / name;
}

} // namespace

std::filesystem::path covers_dir()
{
    return app_path("XDG_CACHE_HOME", ".cache", "covers");
}
std::filesystem::path playlist_snapshots_dir()
{
    return app_path("XDG_CACHE_HOME", ".cache", "playlists");
}

std::filesystem::path settings_file()
{
    return app_path("XDG_CONFIG_HOME", ".config", "settings.json");
}

std::filesystem::path recent_searches_file()
{
    return app_path("XDG_STATE_HOME", ".local/state", "recent_searches.json");
}

std::filesystem::path playback_file()
{
    return app_path("XDG_STATE_HOME", ".local/state", "playback.json");
}

} // namespace slidal
