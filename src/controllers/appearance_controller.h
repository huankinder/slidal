#pragma once

#include "app-window.h"
#include "core/theme/stylesheet.h"

#include <tuple>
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
    struct ScopedStyle {
        int scope;
        ComputedStyle style;
    };
    struct Styles {
        std::map<std::string_view, unsigned> relevant;
        std::map<std::tuple<std::string_view, int, unsigned>, ScopedStyle> entries;
        const ScopedStyle *lookup(std::string_view role, int parent, unsigned state) const;
    };
    using Path = std::filesystem::path;
    using Stamp = std::pair<std::filesystem::file_time_type, std::uintmax_t>;
    using Files = std::map<Path, Stamp>;
    using CompiledStyles = std::map<float, Styles>;
    static CompiledStyles compile(const theme::Stylesheet &sheet, const std::function<slint::Image(const Path &)> &load_image);
    void reload();
    const Styles &styles(float width) const;
    static Stamp stamp(const Path &path);

    slint::ComponentHandle<AppWindow> window_;
    Path directory_;
    Files watched_, active_;
    CompiledStyles styles_;
    slint::Timer timer_;
};
} // namespace slidal
