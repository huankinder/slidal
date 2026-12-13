#pragma once

#include "app-window.h"

#include <cstdint>
#include <deque>
#include <filesystem>
#include <optional>
#include <string_view>
#include <vector>

namespace slidal
{

struct PlaybackSnapshot {
    Track current;
    PlayContext source;
    std::uint64_t position_ms{};
    std::vector<Track> queue;
    std::vector<Track> context;
    std::vector<Track> preceding;
    std::deque<Track> history;
    int manual_count{};
    bool shuffled{};
    RepeatMode repeat{RepeatMode::Off};

    bool save(const std::filesystem::path &path, std::string_view user) const;
    static std::optional<PlaybackSnapshot> load(const std::filesystem::path &path, std::string_view user);
};

} // namespace slidal
