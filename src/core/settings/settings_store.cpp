#include "settings_store.h"

#include "languages.h"

#include "core/app_paths.h"
#include "core/tidal/json.h"

#include <simdjson.h>

#include <filesystem>
#include <fstream>
#include <optional>
#include <sstream>

namespace slidal
{

namespace
{

constexpr std::string_view k_version = "1";

std::string_view theme_id_name(ThemeId id)
{
    switch (id) {
    case ThemeId::plum_dark:
        return "plum-dark";
    case ThemeId::olive_dark:
        return "olive-dark";
    case ThemeId::espresso_dark:
        return "espresso-dark";
    case ThemeId::graphite_dark:
        return "graphite-dark";
    case ThemeId::cobalt_dark:
        return "cobalt-dark";
    case ThemeId::honey_dark:
        return "honey-dark";
    case ThemeId::linen_light:
        return "linen-light";
    case ThemeId::linen_dark:
        return "linen-dark";
    case ThemeId::cobalt_light:
        return "cobalt-light";
    case ThemeId::forest_dark:
        return "forest-dark";
    }
    return "cobalt-dark";
}

std::string_view video_quality_name(VideoQualityTier quality)
{
    switch (quality) {
    case VideoQualityTier::best:
        return "best";
    case VideoQualityTier::medium:
        return "medium";
    case VideoQualityTier::data_saver:
        return "data-saver";
    }
    return "best";
}

std::optional<VideoQualityTier> parse_video_quality(std::string_view name)
{
    if (name == "best")
        return VideoQualityTier::best;
    if (name == "medium")
        return VideoQualityTier::medium;
    if (name == "data-saver")
        return VideoQualityTier::data_saver;
    return std::nullopt;
}

std::string_view loudness_mode_name(LoudnessMode mode)
{
    switch (mode) {
    case LoudnessMode::off:
        return "off";
    case LoudnessMode::track:
        return "track";
    case LoudnessMode::album:
        return "album";
    }
    return "album";
}

std::optional<LoudnessMode> parse_normalization_mode(std::string_view name)
{
    if (name == "off")
        return LoudnessMode::off;
    if (name == "track")
        return LoudnessMode::track;
    if (name == "album")
        return LoudnessMode::album;
    return std::nullopt;
}

std::optional<ThemeId> parse_theme_id(std::string_view name)
{
    if (name == "plum-dark")
        return ThemeId::plum_dark;
    if (name == "olive-dark")
        return ThemeId::olive_dark;
    if (name == "espresso-dark")
        return ThemeId::espresso_dark;
    if (name == "graphite-dark")
        return ThemeId::graphite_dark;
    if (name == "cobalt-dark")
        return ThemeId::cobalt_dark;
    if (name == "honey-dark")
        return ThemeId::honey_dark;
    if (name == "linen-light")
        return ThemeId::linen_light;
    if (name == "linen-dark")
        return ThemeId::linen_dark;
    if (name == "cobalt-light")
        return ThemeId::cobalt_light;
    if (name == "forest-dark")
        return ThemeId::forest_dark;
    return std::nullopt;
}

std::string read_file(const std::filesystem::path &path)
{
    std::ifstream stream(path, std::ios::binary);
    if (!stream)
        return {};
    std::ostringstream buffer;
    buffer << stream.rdbuf();
    return buffer.str();
}

} // namespace

SettingsStore::SettingsStore() : path_(settings_file())
{
    if (path_.empty())
        return;
    std::error_code ec;
    std::filesystem::create_directories(path_.parent_path(), ec);
    load();
}

void SettingsStore::load()
{
    if (path_.empty())
        return;

    const std::string body = read_file(path_);
    if (body.empty())
        return;

    simdjson::dom::parser parser;
    simdjson::dom::element root;
    if (parser.parse(body).get(root) != simdjson::SUCCESS)
        return;

    const auto quality = tidal::json::str(root, "streaming_quality");
    if (const auto parsed = tidal::parse_quality(quality))
        settings_.streaming_quality = *parsed;

    const auto video_quality = tidal::json::str(root, "video_quality");
    if (const auto parsed = parse_video_quality(video_quality))
        settings_.video_quality = *parsed;

    const auto normalization_mode = tidal::json::str(root, "normalization_mode");
    if (const auto parsed = parse_normalization_mode(normalization_mode))
        settings_.normalization_mode = *parsed;

    const auto normalization_target = tidal::json::real(root, "normalization_target", -16.0);
    if (normalization_target >= -60.0 && normalization_target <= 0.0)
        settings_.normalization_target = static_cast<float>(normalization_target);

    auto &eq = settings_.equalizer;
    const double preamp = tidal::json::real(root, "eq_preamp_db");
    if (preamp >= -24 && preamp <= 0)
        eq.preamp_db = preamp;
    if (auto bands = tidal::json::array(root, "eq_bands")) {
        for (auto row : *bands) {
            if (eq.bands.size() == audio::EqSettings::max_bands)
                break;
            audio::EqBand band;
            int64_t shape{}, slope{};
            if (row["shape"].get_int64().get(shape) || shape < 0 || shape > 4 ||
                row["slope"].get_int64().get(slope) || slope < 6 || slope > 96 || slope % 6)
                continue;
            band.shape = static_cast<audio::EqShape>(shape);
            band.slope = static_cast<int>(slope);
            band.hz = tidal::json::real(row, "hz");
            band.gain_db = tidal::json::real(row, "gain_db");
            band.q = tidal::json::real(row, "q");
            band.bypassed = tidal::json::boolean(row, "bypassed");
            if (band.hz >= 20 && band.hz <= 20000 && band.q >= 0.1 && band.q <= 12 &&
                band.gain_db >= -12 && band.gain_db <= 12)
                eq.bands.push_back(band);
        }
    }

    const double volume = tidal::json::real(root, "volume", -1.0);
    if (volume >= 0.0 && volume <= 100.0) {
        settings_.volume.percent = volume;
        if (tidal::json::str(root, "volume_curve") == "linear")
            settings_.volume.curve = audio::VolumeCurve::linear;
    }

    const auto theme_kind = tidal::json::str(root, "theme_kind");
    if (const auto parsed = parse_theme_id(theme_kind))
        settings_.theme_kind = *parsed;

    const auto sidebar_collapsed = tidal::json::integer(root, "sidebar_collapsed", -1);
    if (sidebar_collapsed >= 0)
        settings_.sidebar_collapsed = sidebar_collapsed != 0;

    settings_.sidebar.library_open = tidal::json::boolean(root, "sidebar_library_open", true);
    settings_.player_panel_pinned = tidal::json::boolean(root, "player_panel_pinned");
    const auto panel_tab = tidal::json::str(root, "player_panel_tab");
    if (settings_.player_panel_pinned && (panel_tab == "queue" || panel_tab == "lyrics"))
        settings_.player_panel_tab = panel_tab;
    const auto tab = tidal::json::str(root, "now_playing_tab");
    if (tab == "queue" || tab == "lyrics" || tab == "credits" || tab == "similar")
        settings_.now_playing_tab = tab;
    settings_.sidebar.classic_library_open = tidal::json::boolean(root, "classic_library_open", true);
    auto read_keys = [](auto object, const char *key, std::vector<std::string> &keys) {
        if (auto rows = tidal::json::array(object, key)) {
            keys.clear();
            for (auto item : *rows) {
                std::string_view value;
                if (!item.get_string().get(value) && !value.empty())
                    keys.emplace_back(value);
            }
        }
    };
    read_keys(root, "sidebar_order", settings_.sidebar.order);
    read_keys(root, "sidebar_hidden", settings_.sidebar.hidden);
    if (auto layouts = tidal::json::array(root, "explore_layouts")) {
        for (auto layout : *layouts) {
            const auto user = tidal::json::str(layout, "user");
            if (user.empty())
                continue;
            auto &preferences = settings_.explore_layouts[user];
            read_keys(layout, "order", preferences.order);
            read_keys(layout, "hidden", preferences.hidden);
        }
    }
    if (auto layouts = tidal::json::array(root, "home_layouts")) {
        for (auto layout : *layouts) {
            const auto user = tidal::json::str(layout, "user");
            if (user.empty())
                continue;
            auto &preferences = settings_.home_layouts[user];
            read_keys(layout, "order", preferences.order);
            read_keys(layout, "hidden", preferences.hidden);
            if (auto sources = tidal::json::array(layout, "hidden_sources")) {
                for (auto source : *sources) {
                    const auto key = tidal::json::str(source, "key");
                    const auto label = tidal::json::str(source, "label");
                    if (!key.empty() && !label.empty())
                        preferences.hidden_sources.emplace(key, label);
                }
            }
        }
    }
    if (auto rows = tidal::json::array(root, "sidebar_library_layouts")) {
        for (auto row : *rows) {
            const auto theme = tidal::json::str(row, "theme");
            const auto layout = tidal::json::str(row, "layout");
            if (!theme.empty() && is_library_layout_choice(layout))
                settings_.sidebar.library_layouts[theme] = layout;
        }
    }
    if (auto rows = tidal::json::array(root, "pending_track_repairs")) {
        for (auto row : *rows) {
            const auto item = tidal::json::str(row, "item");
            PendingTrackRepair repair{tidal::json::str(row, "user"), tidal::json::str(row, "playlist"),
                tidal::json::str(row, "previous"), tidal::json::str(row, "request"), int(tidal::json::integer(row, "candidate")),
                tidal::json::str(row, "inserted")};
            if (!item.empty() && !repair.user.empty() && !repair.playlist.empty() && !repair.request_id.empty() && repair.candidate > 0)
                settings_.pending_track_repairs.emplace(item, std::move(repair));
        }
    }
    if (auto rows = tidal::json::array(root, "release_sorts")) {
        for (auto row : *rows) {
            const auto category = tidal::json::str(row, "category");
            const auto order = tidal::json::integer(row, "order");
            if (!category.empty() && order >= 1 && order <= 3)
                settings_.release_sorts[category] = static_cast<int>(order);
        }
    }
    if (auto rows = tidal::json::array(root, "library_views")) {
        for (auto row : *rows) {
            const auto category = tidal::json::str(row, "category");
            const auto mode = tidal::json::str(row, "mode");
            if (!category.empty() && (mode == "grid" || mode == "list"))
                settings_.library_views[category] = mode;
        }
    }
    if (auto rows = tidal::json::array(root, "playlist_sorts")) {
        for (auto row : *rows) {
            auto user = tidal::json::str(row, "user");
            auto playlist = tidal::json::str(row, "playlist");
            const auto column = tidal::json::integer(row, "column");
            if (!user.empty() && !playlist.empty() && column > 0 && column <= 5)
                settings_.playlist_sorts[{user, playlist}] = {int(column), tidal::json::boolean(row, "ascending", true)};
        }
    }
    if (auto weights = tidal::json::array(root, "playlist_column_weights"); weights && weights->size() == 4) {
        size_t index = 0;
        for (auto weight : *weights) {
            int64_t value = 0;
            if (weight.get(value) == simdjson::SUCCESS && value >= 0 && value <= 100000)
                settings_.playlist_column_weights[index] = int(value);
            ++index;
        }
    }

    const auto window_maximized = tidal::json::integer(root, "window_maximized", -1);
    if (window_maximized >= 0)
        settings_.window_maximized = window_maximized != 0;

    const auto autoplay = tidal::json::integer(root, "autoplay", -1);
    if (autoplay >= 0)
        settings_.autoplay = autoplay != 0;

    settings_.hardware_acceleration = tidal::json::integer(root, "hardware_acceleration", 1) != 0;

    settings_.show_track_analysis = tidal::json::boolean(root, "show_track_analysis");
    settings_.alphanumeric_keys = tidal::json::boolean(root, "alphanumeric_keys");

    settings_.language = k_languages[language_index(tidal::json::str(root, "language"))].id;
    settings_.bit_perfect = tidal::json::integer(root, "bit_perfect", 0) != 0;
    settings_.bit_perfect_strict = tidal::json::integer(root, "bit_perfect_strict", 0) != 0;
    settings_.audio_output = tidal::json::str(root, "audio_output");

    const auto window_x = tidal::json::integer(root, "window_x", 0);
    const auto window_y = tidal::json::integer(root, "window_y", 0);
    const auto window_width = tidal::json::integer(root, "window_width", 0);
    const auto window_height = tidal::json::integer(root, "window_height", 0);
    if (window_width > 0 && window_height > 0) {
        settings_.window_x = static_cast<int>(window_x);
        settings_.window_y = static_cast<int>(window_y);
        settings_.window_width = static_cast<int>(window_width);
        settings_.window_height = static_cast<int>(window_height);
    }
}

bool SettingsStore::save() const
{
    if (path_.empty())
        return false;

    const auto body = tidal::json::emit([&](tidal::json::Writer &w) {
        w.kv("version", k_version);
        w.kv("streaming_quality", tidal::quality_name(settings_.streaming_quality));
        w.kv("video_quality", video_quality_name(settings_.video_quality));
        w.kv("normalization_mode", loudness_mode_name(settings_.normalization_mode));
        w.kv("normalization_target", settings_.normalization_target);
        w.kv("eq_preamp_db", settings_.equalizer.preamp_db);
        w.arr("eq_bands", [&](tidal::json::Writer &bands) {
            for (const auto &band : settings_.equalizer.bands) {
                bands.obj_item([&](tidal::json::Writer &row) {
                    row.kv("shape", static_cast<int>(band.shape));
                    row.kv("hz", band.hz);
                    row.kv("gain_db", band.gain_db);
                    row.kv("q", band.q);
                    row.kv("slope", band.slope);
                    row.kv("bypassed", band.bypassed);
                });
            }
        });
        w.kv("volume", settings_.volume.percent);
        w.kv("volume_curve", settings_.volume.curve == audio::VolumeCurve::linear ? "linear" : "perceptual");
        w.kv("theme_kind", theme_id_name(settings_.theme_kind));
        w.kv("sidebar_collapsed", settings_.sidebar_collapsed ? 1 : 0);
        w.kv("sidebar_library_open", settings_.sidebar.library_open);
        w.kv("player_panel_pinned", settings_.player_panel_pinned);
        w.kv("player_panel_tab", settings_.player_panel_tab);
        w.kv("now_playing_tab", settings_.now_playing_tab);
        w.kv("classic_library_open", settings_.sidebar.classic_library_open);
        auto write_keys = [](auto &object, const char *key, const std::vector<std::string> &keys) {
            object.arr(key, [&](tidal::json::Writer &rows) {
                for (const auto &id : keys)
                    rows.item(id);
            });
        };
        write_keys(w, "sidebar_order", settings_.sidebar.order);
        write_keys(w, "sidebar_hidden", settings_.sidebar.hidden);
        w.arr("explore_layouts", [&](auto &layouts) {
            for (const auto &[user, preferences] : settings_.explore_layouts) {
                layouts.obj_item([&](auto &layout) {
                    layout.kv("user", user);
                    write_keys(layout, "order", preferences.order);
                    write_keys(layout, "hidden", preferences.hidden);
                });
            }
        });
        w.arr("home_layouts", [&](auto &layouts) {
            for (const auto &[user, preferences] : settings_.home_layouts) {
                layouts.obj_item([&](auto &layout) {
                    layout.kv("user", user);
                    write_keys(layout, "order", preferences.order);
                    write_keys(layout, "hidden", preferences.hidden);
                    layout.arr("hidden_sources", [&](auto &sources) {
                        for (const auto &[key, label] : preferences.hidden_sources) {
                            sources.obj_item([&](auto &source) {
                                source.kv("key", key);
                                source.kv("label", label);
                            });
                        }
                    });
                });
            }
        });
        w.arr("sidebar_library_layouts", [&](auto &rows) {
            for (const auto &[theme, layout] : settings_.sidebar.library_layouts) {
                rows.obj_item([&](auto &row) {
                    row.kv("theme", theme);
                    row.kv("layout", layout);
                });
            }
        });
        w.arr("playlist_column_weights", [&](auto &weights) {
            for (int weight : settings_.playlist_column_weights)
                weights.item(weight);
        });
        w.arr("pending_track_repairs", [&](auto &rows) {
            for (const auto &[item, repair] : settings_.pending_track_repairs)
                rows.obj_item([&](auto &row) {
                    row.kv("item", item);
                    row.kv("user", repair.user);
                    row.kv("playlist", repair.playlist);
                    row.kv("previous", repair.previous_item);
                    row.kv("request", repair.request_id);
                    row.kv("inserted", repair.inserted_item);
                    row.kv("candidate", repair.candidate);
                });
        });
        w.arr("release_sorts", [&](auto &rows) {
            for (const auto &[category, order] : settings_.release_sorts)
                rows.obj_item([&](auto &row) {
                    row.kv("category", category);
                    row.kv("order", order);
                });
        });
        w.arr("library_views", [&](auto &rows) {
            for (const auto &[category, mode] : settings_.library_views) {
                rows.obj_item([&](auto &row) {
                    row.kv("category", category);
                    row.kv("mode", mode);
                });
            }
        });
        w.arr("playlist_sorts", [&](auto &rows) {
            for (const auto &[key, sort] : settings_.playlist_sorts)
                rows.obj_item([&](auto &row) {
                    row.kv("user", key.first);
                    row.kv("playlist", key.second);
                    row.kv("column", sort.column);
                    row.kv("ascending", sort.ascending);
                });
        });
        w.kv("window_maximized", settings_.window_maximized ? 1 : 0);
        w.kv("autoplay", settings_.autoplay ? 1 : 0);
        w.kv("show_track_analysis", settings_.show_track_analysis);
        w.kv("alphanumeric_keys", settings_.alphanumeric_keys);
        w.kv("language", settings_.language);
        w.kv("audio_output", settings_.audio_output);
        w.kv("bit_perfect", settings_.bit_perfect ? 1 : 0);
        w.kv("bit_perfect_strict", settings_.bit_perfect_strict ? 1 : 0);
        w.kv("hardware_acceleration", settings_.hardware_acceleration ? 1 : 0);
        if (settings_.window_geometry_valid()) {
            w.kv("window_x", settings_.window_x);
            w.kv("window_y", settings_.window_y);
            w.kv("window_width", settings_.window_width);
            w.kv("window_height", settings_.window_height);
        }
    });

    const std::filesystem::path tmp = path_.string() + ".tmp";
    {
        std::ofstream stream(tmp, std::ios::binary | std::ios::trunc);
        stream.write(body.data(), static_cast<std::streamsize>(body.size()));
        stream.close();
        if (!stream)
            return false;
    }
    std::error_code ec;
    std::filesystem::rename(tmp, path_, ec);
    if (ec) {
        std::filesystem::remove(tmp, ec);
        return false;
    }
    return true;
}

void SettingsStore::set_streaming_quality(tidal::StreamingQuality quality)
{
    if (quality == settings_.streaming_quality)
        return;
    settings_.streaming_quality = quality;
    save();
}

void SettingsStore::set_video_quality(VideoQualityTier quality)
{
    if (quality == settings_.video_quality)
        return;
    settings_.video_quality = quality;
    save();
}

void SettingsStore::set_normalization_mode(LoudnessMode mode)
{
    if (mode == settings_.normalization_mode)
        return;
    settings_.normalization_mode = mode;
    save();
}

void SettingsStore::set_normalization_target(float target)
{
    if (target < -60.0f || target > 0.0f || target == settings_.normalization_target)
        return;
    settings_.normalization_target = target;
    save();
}

void SettingsStore::set_equalizer(const audio::EqSettings &equalizer)
{
    if (settings_.equalizer == equalizer)
        return;
    settings_.equalizer = equalizer;
    save();
}

void SettingsStore::set_volume(audio::Volume volume)
{
    if (volume.percent < 0.0 || volume.percent > 100.0 || volume == settings_.volume)
        return;
    settings_.volume = volume;
    save();
}

void SettingsStore::set_theme_kind(ThemeId kind)
{
    if (kind == settings_.theme_kind)
        return;
    settings_.theme_kind = kind;
    save();
}

bool SettingsStore::set_pending_repair(const std::string &item, PendingTrackRepair repair)
{
    settings_.pending_track_repairs[item] = std::move(repair);
    return save();
}

void SettingsStore::finish_repair(const std::string &item)
{
    if (settings_.pending_track_repairs.erase(item))
        save();
}

void SettingsStore::set_playlist_sort(std::string user, std::string playlist, PlaylistSortPreference sort)
{
    if (user.empty() || playlist.empty())
        return;
    auto key = std::make_pair(std::move(user), std::move(playlist));
    if (sort.column == 0)
        settings_.playlist_sorts.erase(key);
    else
        settings_.playlist_sorts[key] = sort;
    save();
}

void SettingsStore::set_explore_preferences(const std::string &user, const ExplorePreferences &preferences)
{
    if (user.empty())
        return;
    settings_.explore_layouts[user] = preferences;
    save();
}

void SettingsStore::set_home_preferences(const std::string &user, const HomePreferences &preferences)
{
    if (user.empty())
        return;
    settings_.home_layouts[user] = preferences;
    save();
}

void SettingsStore::set_player_panel(std::string tab, bool pinned, std::string panel_tab)
{
    if (!pinned)
        panel_tab.clear();
    if (settings_.now_playing_tab == tab && settings_.player_panel_pinned == pinned
        && settings_.player_panel_tab == panel_tab)
        return;
    settings_.now_playing_tab = std::move(tab);
    settings_.player_panel_tab = std::move(panel_tab);
    settings_.player_panel_pinned = pinned;
    save();
}

void SettingsStore::set_library_view(const std::string &category, const std::string &mode)
{
    if (category.empty() || (mode != "grid" && mode != "list"))
        return;
    settings_.library_views[category] = mode;
    save();
}

void SettingsStore::set_release_sort(const std::string &category, int order)
{
    if (order == 0)
        settings_.release_sorts.erase(category);
    else
        settings_.release_sorts[category] = order;
    save();
}

void SettingsStore::set_playlist_column_weights(std::array<int, 4> weights)
{
    settings_.playlist_column_weights = weights;
    save();
}

void SettingsStore::set_sidebar_collapsed(bool collapsed)
{
    if (collapsed == settings_.sidebar_collapsed)
        return;
    settings_.sidebar_collapsed = collapsed;
    save();
}

void SettingsStore::set_autoplay(bool enabled)
{
    if (enabled == settings_.autoplay)
        return;
    settings_.autoplay = enabled;
    save();
}

void SettingsStore::set_sidebar_preferences(const SidebarPreferences &preferences)
{
    settings_.sidebar = preferences;
    save();
}

void SettingsStore::set_language(std::string_view language)
{
    if (language == settings_.language)
        return;
    settings_.language = language;
    save();
}

void SettingsStore::set_bit_perfect(bool enabled, bool strict)
{
    if (settings_.bit_perfect == enabled && settings_.bit_perfect_strict == strict)
        return;
    settings_.bit_perfect = enabled;
    settings_.bit_perfect_strict = strict;
    save();
}

void SettingsStore::set_audio_output(std::string_view output)
{
    if (settings_.audio_output == output)
        return;
    settings_.audio_output = output;
    save();
}

void SettingsStore::set_hardware_acceleration(bool enabled)
{
    if (enabled == settings_.hardware_acceleration)
        return;
    settings_.hardware_acceleration = enabled;
    save();
}

void SettingsStore::set_show_track_analysis(bool enabled)
{
    if (enabled == settings_.show_track_analysis)
        return;
    settings_.show_track_analysis = enabled;
    save();
}

void SettingsStore::set_alphanumeric_keys(bool enabled)
{
    if (enabled == settings_.alphanumeric_keys)
        return;
    settings_.alphanumeric_keys = enabled;
    save();
}

void SettingsStore::set_window_maximized(bool maximized)
{
    if (maximized == settings_.window_maximized)
        return;
    settings_.window_maximized = maximized;
    save();
}

void SettingsStore::set_window_geometry(int x, int y, int width, int height)
{
    if (width <= 0 || height <= 0)
        return;
    if (x == settings_.window_x && y == settings_.window_y && width == settings_.window_width && height == settings_.window_height && !settings_.window_maximized)
        return;
    settings_.window_x = x;
    settings_.window_y = y;
    settings_.window_width = width;
    settings_.window_height = height;
    settings_.window_maximized = false;
    save();
}

} // namespace slidal
