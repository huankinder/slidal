#include "settings_controller.h"

#include "controllers/player_controller.h"
#include "core/autostart.h"
#include "core/last_fm/auth.h"
#include "core/settings/languages.h"
#include "core/tidal/client.h"

#include <algorithm>
#include <format>
#include <memory>
#include <thread>
#include <utility>
#include <vector>

namespace slidal
{

namespace
{

tidal::StreamingQuality to_core_quality(StreamingQuality quality)
{
    switch (quality) {
    case StreamingQuality::Low:
        return tidal::StreamingQuality::low;
    case StreamingQuality::High:
        return tidal::StreamingQuality::high;
    case StreamingQuality::Lossless:
        return tidal::StreamingQuality::lossless;
    case StreamingQuality::HiResLossless:
        return tidal::StreamingQuality::hi_res_lossless;
    }
    return tidal::StreamingQuality::hi_res_lossless;
}

StreamingQuality to_ui_quality(tidal::StreamingQuality quality)
{
    switch (quality) {
    case tidal::StreamingQuality::low:
        return StreamingQuality::Low;
    case tidal::StreamingQuality::high:
        return StreamingQuality::High;
    case tidal::StreamingQuality::lossless:
        return StreamingQuality::Lossless;
    case tidal::StreamingQuality::hi_res_lossless:
        return StreamingQuality::HiResLossless;
    }
    return StreamingQuality::HiResLossless;
}

VideoQualityTier to_core_video_quality(VideoQuality quality)
{
    switch (quality) {
    case VideoQuality::Best:
        return VideoQualityTier::best;
    case VideoQuality::Medium:
        return VideoQualityTier::medium;
    case VideoQuality::DataSaver:
        return VideoQualityTier::data_saver;
    }
    return VideoQualityTier::best;
}

VideoQuality to_ui_video_quality(VideoQualityTier quality)
{
    switch (quality) {
    case VideoQualityTier::best:
        return VideoQuality::Best;
    case VideoQualityTier::medium:
        return VideoQuality::Medium;
    case VideoQualityTier::data_saver:
        return VideoQuality::DataSaver;
    }
    return VideoQuality::Best;
}

LoudnessMode to_core_normalization_mode(NormalizationMode mode)
{
    switch (mode) {
    case NormalizationMode::Off:
        return LoudnessMode::off;
    case NormalizationMode::Track:
        return LoudnessMode::track;
    case NormalizationMode::Album:
        return LoudnessMode::album;
    }
    return LoudnessMode::album;
}

NormalizationMode to_ui_normalization_mode(LoudnessMode mode)
{
    switch (mode) {
    case LoudnessMode::off:
        return NormalizationMode::Off;
    case LoudnessMode::track:
        return NormalizationMode::Track;
    case LoudnessMode::album:
        return NormalizationMode::Album;
    }
    return NormalizationMode::Album;
}

ThemeId to_theme_id(ThemeKind kind)
{
    switch (kind) {
    case ThemeKind::PlumDark:
        return ThemeId::plum_dark;
    case ThemeKind::OliveDark:
        return ThemeId::olive_dark;
    case ThemeKind::EspressoDark:
        return ThemeId::espresso_dark;
    case ThemeKind::GraphiteDark:
        return ThemeId::graphite_dark;
    case ThemeKind::CobaltDark:
        return ThemeId::cobalt_dark;
    case ThemeKind::HoneyDark:
        return ThemeId::honey_dark;
    case ThemeKind::LinenLight:
        return ThemeId::linen_light;
    case ThemeKind::LinenDark:
        return ThemeId::linen_dark;
    case ThemeKind::CobaltLight:
        return ThemeId::cobalt_light;
    case ThemeKind::ForestDark:
        return ThemeId::forest_dark;
    }
    return ThemeId::cobalt_dark;
}

ThemeKind to_theme_kind(ThemeId id)
{
    switch (id) {
    case ThemeId::plum_dark:
        return ThemeKind::PlumDark;
    case ThemeId::olive_dark:
        return ThemeKind::OliveDark;
    case ThemeId::espresso_dark:
        return ThemeKind::EspressoDark;
    case ThemeId::graphite_dark:
        return ThemeKind::GraphiteDark;
    case ThemeId::cobalt_dark:
        return ThemeKind::CobaltDark;
    case ThemeId::honey_dark:
        return ThemeKind::HoneyDark;
    case ThemeId::linen_light:
        return ThemeKind::LinenLight;
    case ThemeId::linen_dark:
        return ThemeKind::LinenDark;
    case ThemeId::cobalt_light:
        return ThemeKind::CobaltLight;
    case ThemeId::forest_dark:
        return ThemeKind::ForestDark;
    }
    return ThemeKind::CobaltDark;
}
}

SettingsController::SettingsController(SettingsStore &settings, PlayerController &player,
                                       tidal::TidalClient &client, slint::ComponentHandle<AppWindow> window)
    : settings_(settings), player_(player), client_(client), window_(std::move(window))
{
    const auto &view = window_->global<SettingsView>();
    auto weak = slint::ComponentWeakHandle<AppWindow>(window_);
    std::thread([weak] {
        const auto state = last_fm::playback_session().empty() ? LastFmLinkState::Idle : LastFmLinkState::Linked;
        slint::invoke_from_event_loop([weak, state] {
            if (auto window = weak.lock()) {
                const auto &view = (*window)->global<SettingsView>();
                if (view.get_last_fm_state() == LastFmLinkState::Working)
                    view.set_last_fm_state(state);
            }
        });
    }).detach();

    const auto &panel = window_->global<ListeningView>();
    panel.set_last_tab(slint::SharedString{settings_.get().now_playing_tab});
    panel.set_pinned(settings_.get().player_panel_pinned);
    panel.on_remember([this](const slint::SharedString &tab, bool pinned, const slint::SharedString &panel_tab) {
        settings_.set_player_panel(std::string(tab), pinned, std::string(panel_tab));
    });
    view.on_library_view_for([this](const slint::SharedString &category, int /* revision */) {
        const auto &views = settings_.get().library_views;
        const auto found = views.find(std::string(category));
        return found == views.end() ? slint::SharedString{} : slint::SharedString{found->second};
    });
    view.on_set_library_view([this](const slint::SharedString &category, const slint::SharedString &mode) {
        settings_.set_library_view(std::string(category), std::string(mode));
        const auto &settings_view = window_->global<SettingsView>();
        settings_view.set_library_view_revision(settings_view.get_library_view_revision() + 1);
    });
    view.set_show_track_analysis(settings_.get().show_track_analysis);
    view.set_alphanumeric_keys(settings_.get().alphanumeric_keys);
    view.set_linear_volume(settings_.get().volume.curve == audio::VolumeCurve::linear);
    view.on_linear_volume_changed([this](bool linear) {
        player_.set_volume_curve(linear ? audio::VolumeCurve::linear : audio::VolumeCurve::perceptual);
        window_->global<SettingsView>().set_linear_volume(linear);
    });
    view.on_show_track_analysis_changed([this](bool enabled) {
        settings_.set_show_track_analysis(enabled);
        window_->global<SettingsView>().set_show_track_analysis(enabled);
    });
    view.on_alphanumeric_keys_changed([this](bool enabled) {
        settings_.set_alphanumeric_keys(enabled);
        window_->global<SettingsView>().set_alphanumeric_keys(enabled);
    });

    std::vector<slint::SharedString> names;
    names.reserve(k_languages.size());
    for (const auto &language : k_languages)
        names.emplace_back(language.name);
    window_->global<SettingsView>().set_language_options(
        std::make_shared<slint::VectorModel<slint::SharedString>>(std::move(names)));

    if (!set_language(language_index(settings_.get().language)))
        set_language(0);
}

void SettingsController::open()
{
    window_->global<Navigation>().set_page(NavPage::Settings);
    publish();
}

void SettingsController::set_quality(StreamingQuality quality)
{
    settings_.set_streaming_quality(to_core_quality(quality));
    publish();
    player_.apply_quality_change();
}

void SettingsController::set_video_quality(VideoQuality quality)
{
    settings_.set_video_quality(to_core_video_quality(quality));
    publish();
}

void SettingsController::set_theme_kind(ThemeKind kind)
{
    settings_.set_theme_kind(to_theme_id(kind));
}

void SettingsController::set_autoplay(bool enabled)
{
    settings_.set_autoplay(enabled);
    publish();
}

void SettingsController::set_hardware_acceleration(bool enabled)
{
    settings_.set_hardware_acceleration(enabled);
    window_->global<SettingsView>().set_hardware_acceleration(settings_.get().hardware_acceleration);
}

void SettingsController::set_launch_at_login(bool enabled)
{
#ifdef __linux__
    auto &view = window_->global<SettingsView>();
    if (view.get_launch_at_login_pending())
        return;
    view.set_launch_at_login_pending(true);
    auto weak = slint::ComponentWeakHandle<AppWindow>(window_);
    std::thread([weak, enabled] {
        autostart::set_enabled(enabled);
        const bool registered = autostart::enabled();
        slint::invoke_from_event_loop([weak, registered, enabled] {
            if (auto window = weak.lock()) {
                auto &settings_view = (*window)->global<SettingsView>();
                settings_view.set_launch_at_login(registered);
                settings_view.set_launch_at_login_failed(registered != enabled);
                settings_view.set_launch_at_login_pending(false);
            }
        });
    }).detach();
#else
    autostart::set_enabled(enabled);
    publish();
#endif
}

void SettingsController::set_normalization_mode(NormalizationMode mode)
{
    settings_.set_normalization_mode(to_core_normalization_mode(mode));
    publish();
    player_.apply_normalization_change(settings_.get().normalization_target);
}

void SettingsController::set_normalization_target(float target)
{
    settings_.set_normalization_target(std::clamp(target, -24.0f, -10.0f));
    player_.apply_normalization_change(settings_.get().normalization_target);
}

bool SettingsController::set_language(int index)
{
    auto &view = window_->global<SettingsView>();
    if (index >= 0 && index < static_cast<int>(k_languages.size())) {
        const auto &language = k_languages[index];
        if (slint::select_bundled_translation(language.id)) {
            settings_.set_language(language.id);
            client_.set_locale(language.tidal_locale);
            view.set_language_index(index);
            return true;
        }
    }
    view.set_language_index(language_index(settings_.get().language));
    return false;
}

void SettingsController::restore_theme()
{
    window_->global<Theme>().set_kind(to_theme_kind(settings_.get().theme_kind));
}

void SettingsController::clear_cover_cache()
{
    const CoverCacheSummary summary = slidal::clear_cover_cache();
    const double megabytes = static_cast<double>(summary.bytes) / (1024.0 * 1024.0);
    window_->global<Notifier>().invoke_cover_cache_cleared(
        static_cast<int>(summary.files), slint::SharedString{std::format("{:.1f}", megabytes)});
}

void SettingsController::publish()
{
    window_->global<SettingsView>().set_quality(
        to_ui_quality(settings_.get().streaming_quality));
    window_->global<SettingsView>().set_video_quality(
        to_ui_video_quality(settings_.get().video_quality));
    window_->global<SettingsView>().set_normalization_mode(
        to_ui_normalization_mode(settings_.get().normalization_mode));
    window_->global<SettingsView>().set_normalization_target(
        settings_.get().normalization_target);
    window_->global<SettingsView>().set_autoplay(settings_.get().autoplay);
    window_->global<SettingsView>().set_hardware_acceleration(settings_.get().hardware_acceleration);
    window_->global<SettingsView>().set_launch_at_login(autostart::enabled());
}

} // namespace slidal
