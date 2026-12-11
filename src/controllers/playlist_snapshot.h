#pragma once

#include "app-window.h"

#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

namespace slidal
{

struct PlaylistSnapshot {
    std::int64_t modified_at{};
    std::vector<Song> songs;
};

class PlaylistSnapshotStore
{
  public:
    explicit PlaylistSnapshotStore(std::filesystem::path directory);
    bool contains(std::string_view user, std::string_view playlist) const;
    std::optional<PlaylistSnapshot> load(std::string_view user, std::string_view playlist) const;
    bool save(std::string_view user, std::string_view playlist, std::int64_t modified_at,
              std::span<const Song> songs) const;
    void erase(std::string_view user, std::string_view playlist) const;

  private:
    std::filesystem::path path_for(std::string_view user, std::string_view playlist) const;
    std::filesystem::path directory_;
};

} // namespace slidal
