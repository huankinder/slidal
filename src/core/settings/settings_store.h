#pragma once

#include "core/tidal/playback.h"
#include "core/audio/equalizer.h"
#include "core/audio/volume.h"
#include "sidebar_preferences.h"
#include "home_preferences.h"

#include <array>
#include <map>
#include <filesystem>
#include <string>
#include <string_view>

namespace slidal
{

enum class ThemeId {
    plum_dark,
    olive_dark,
    espresso_dark,
    graphite_dark,
    cobalt_dark,
    honey_dark,
    linen_light,
    linen_dark,
    cobalt_light,
    forest_dark,
};

enum class VideoQualityTier { best,
                              medium,
                              data_saver };

enum class LoudnessMode { off,
                          track,
                          album };

struct PlaylistSortPreference {
    int column = 0;
    bool ascending = true;
};

struct PendingTrackRepair {
    std::string user;
    std::string playlist;
    std::string previous_item;
    std::string request_id;
    int candidate = 0;
    std::string inserted_item;
};

struct Settings {
    tidal::StreamingQuality streaming_quality{tidal::StreamingQuality::hi_res_lossless};
    VideoQualityTier video_quality{VideoQualityTier::best};
    LoudnessMode normalization_mode{LoudnessMode::album};
    float normalization_target{-16.0f};
    audio::Volume volume;
    audio::EqSettings equalizer;
    ThemeId theme_kind{ThemeId::cobalt_dark};
    bool sidebar_collapsed{false};
    SidebarPreferences sidebar;
    std::map<std::string, HomePreferences> home_layouts;
    std::map<std::string, ExplorePreferences> explore_layouts;
    std::array<int, 4> playlist_column_weights{};
    std::map<std::string, PendingTrackRepair> pending_track_repairs;
    std::map<std::pair<std::string, std::string>, PlaylistSortPreference> playlist_sorts;
    std::map<std::string, int> release_sorts;
    std::map<std::string, std::string> library_views;
    std::string now_playing_tab;
    std::string player_panel_tab;
    bool player_panel_pinned{false};
    bool window_maximized{false};
    int window_x{0};
    int window_y{0};
    int window_width{0};
    int window_height{0};
    bool autoplay{true};
    bool hardware_acceleration{true};
    bool show_track_analysis{false};
    bool alphanumeric_keys{false};
    std::string language{"en"};
    std::string audio_output;
    bool bit_perfect{false};
    bool bit_perfect_strict{false};

    [[nodiscard]] bool window_geometry_valid() const { return window_width > 0 && window_height > 0; }
};

class SettingsStore
{
  public:
    SettingsStore();

    [[nodiscard]] const Settings &get() const { return settings_; }

    void set_streaming_quality(tidal::StreamingQuality quality);
    void set_video_quality(VideoQualityTier quality);
    void set_normalization_mode(LoudnessMode mode);
    void set_normalization_target(float target);
    void set_equalizer(const audio::EqSettings &equalizer);
    void set_volume(audio::Volume volume);
    void set_theme_kind(ThemeId kind);
    bool set_pending_repair(const std::string &item, PendingTrackRepair repair);
    void finish_repair(const std::string &item);
    void set_playlist_sort(std::string user, std::string playlist, PlaylistSortPreference sort);
    void set_release_sort(const std::string &category, int order);
    void set_library_view(const std::string &category, const std::string &mode);
    void set_player_panel(std::string tab, bool pinned, std::string panel_tab);
    void set_playlist_column_weights(std::array<int, 4> weights);
    void set_sidebar_collapsed(bool collapsed);
    void set_sidebar_preferences(const SidebarPreferences &preferences);
    void set_home_preferences(const std::string &user, const HomePreferences &preferences);
    void set_explore_preferences(const std::string &user, const ExplorePreferences &preferences);
    void set_autoplay(bool enabled);
    void set_language(std::string_view language);
    void set_bit_perfect(bool enabled, bool strict);
    void set_audio_output(std::string_view output);
    void set_hardware_acceleration(bool enabled);
    void set_show_track_analysis(bool enabled);
    void set_alphanumeric_keys(bool enabled);
    void set_window_maximized(bool maximized);
    void set_window_geometry(int x, int y, int width, int height);

  private:
    void load();
    bool save() const;

    Settings settings_;
    std::filesystem::path path_;
};

} // namespace slidal
