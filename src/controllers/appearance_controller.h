#pragma once

#include "app-window.h"
#include "core/theme/artwork.h"
#include "core/theme/stylesheet.h"

#include <tuple>
#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace slidal
{
class AppearanceController
{
  public:
    AppearanceController(slint::ComponentHandle<AppWindow> window, std::filesystem::path directory);

  private:
    struct ArtworkBinding {
        std::string name;
        theme::Property kind;
        std::string expression;
    };

    struct ComputedStyle {
        std::vector<ArtworkBinding> artwork_values;
        theme::ArtworkSources sources;
        uint64_t player_generation = 0;
        uint64_t album_generation = 0;
        ResolvedAppearance appearance{};
        std::map<std::string, StyleValue, std::less<>> values;
    };

    struct ScopedStyle {
        int scope;
        mutable ComputedStyle style;
    };

    struct Styles {
        float artwork_area_weight = 0;
        std::map<std::string_view, unsigned> relevant;
        std::map<std::tuple<std::string_view, int, unsigned>, ScopedStyle> entries;
        const ScopedStyle *lookup(std::string_view role, int parent, unsigned state) const;
    };

    using Path = std::filesystem::path;
    using Stamp = std::pair<std::filesystem::file_time_type, std::uintmax_t>;
    using Files = std::map<Path, Stamp>;
    using CompiledStyles = std::map<float, Styles>;
    using Images = std::map<Path, slint::Image>;

    struct FileTheme {
        theme::Stylesheet sheet;
        CompiledStyles styles;
        Images images;
        Path editor_directory;
    };

    struct Preview {
        std::string rule;
        CompiledStyles styles;
    };

    static CompiledStyles compile(const theme::Stylesheet &sheet,
                                  const std::function<slint::Image(const Path &)> &load_image,
                                  const Path &preview_directory = {});
    static slint::Image load_image(const Path &path, Images &images, Files &dependencies);
    CompiledStyles compile_preview(const std::string &rule, Files &dependencies) const;
    std::string preview_rule(std::string_view role, unsigned states, std::string_view property, std::string_view value);
    void refresh_preview();
    void discard_preview();
    void publish();
    bool reload(std::optional<std::string_view> selection = std::nullopt);
    void refresh_theme_list();
    void read_theme_metadata(const Path &relative_folder, ThemeItem &item);
    const Styles &styles(float width) const;
    static Stamp stamp(const Path &path);

    slint::ComponentHandle<AppWindow> window_;
    Path directory_;
    std::vector<std::string> listed_themes_;
    Files theme_metadata_;
    Files watched_;
    Files active_;
    const ComputedStyle *computed_style(std::string_view role, int parent, unsigned state, float width);
    struct PaletteCache {
        slint::Image cover;
        float area_weight = 0;
        theme::ArtworkPalette colors = theme::artwork_palette({});
        uint64_t generation = 1;
        void update(const slint::Image &image, float weight);
    };
    PaletteCache player_palette_;
    PaletteCache album_palette_;
    FileTheme files_;
    std::optional<Preview> preview_;
    Files preview_dependencies_;
    slint::Timer timer_;
};
} // namespace slidal
