#pragma once

#include "app-window.h"

#include <array>
#include <filesystem>
#include <map>
#include <string_view>

namespace slidal
{
class AppearanceController
{
  public:
    AppearanceController(slint::ComponentHandle<AppWindow> window, std::filesystem::path directory);

  private:
    struct ComputedStyle {
        ResolvedAppearance appearance{};
        std::map<std::string, StyleValue, std::less<>> values;
    };
    using Styles = std::map<std::string_view, std::array<ComputedStyle, 4>>;
    using Path = std::filesystem::path;
    using Stamp = std::pair<std::filesystem::file_time_type, std::uintmax_t>;
    using Files = std::map<Path, Stamp>;
    void reload();
    const Styles &styles(float width) const;
    static Stamp stamp(const Path &path);

    slint::ComponentHandle<AppWindow> window_;
    Path directory_;
    Files watched_, active_;
    std::map<float, Styles> styles_;
    slint::Timer timer_;
};
} // namespace slidal
