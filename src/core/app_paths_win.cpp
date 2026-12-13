#include "core/app_paths.h"

#include <windows.h>
#include <shlobj.h>

#include <filesystem>

namespace slidal
{

namespace
{

constexpr std::string_view k_app_dir = "slidal";

std::filesystem::path app_dir()
{
    PWSTR path = nullptr;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, KF_FLAG_CREATE, nullptr, &path))) {
        std::filesystem::path result{path};
        CoTaskMemFree(path);
        return result / k_app_dir;
    }

    return std::filesystem::temp_directory_path() / k_app_dir;
}

} // namespace

std::filesystem::path covers_dir()
{
    return app_dir() / "covers";
}
std::filesystem::path playlist_snapshots_dir()
{
    return app_dir() / "playlists";
}
std::filesystem::path settings_file()
{
    return app_dir() / "settings.json";
}
std::filesystem::path recent_searches_file()
{
    return app_dir() / "recent_searches.json";
}

std::filesystem::path playback_file()
{
    return app_dir() / "playback.json";
}

} // namespace slidal
