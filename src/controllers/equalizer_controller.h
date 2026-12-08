#pragma once

#include "app-window.h"
#include "core/audio/audio_engine.h"
#include "core/settings/settings_store.h"

#include <chrono>
#include <condition_variable>

namespace slidal
{

class EqualizerController
{
  public:
    EqualizerController(const EqualizerView &view, audio::AudioEngine &engine, SettingsStore &store);
    ~EqualizerController();

  private:
    void apply();
    void refresh_spectrum();
    void refresh_meter(bool active);
    void analyze(std::stop_token stop);
    const EqualizerView &view_;
    audio::AudioEngine &engine_;
    SettingsStore &store_;
    audio::EqSettings settings_;
    slint::Timer save_timer_;
    double curve_rate_{};
    std::mutex spectrum_mutex_;
    std::condition_variable_any spectrum_ready_;
    bool analysis_active_{false};
    std::array<std::string, 2> paths_;
    std::uint64_t path_generation_{};
    std::chrono::steady_clock::time_point path_time_{};
    std::uint64_t displayed_generation_{};
    std::jthread analyzer_;
    bool spectrum_open_{false};
    bool meter_active_{false};
    std::uint64_t meter_generation_{};
    std::chrono::steady_clock::time_point meter_updated_{};
    struct MeterChannel {
        float level{-60};
        float peak{-60};
        std::chrono::steady_clock::time_point hold_until{};
        std::chrono::steady_clock::time_point over_until{};
    };
    std::array<MeterChannel, 2> meter_;
};

} // namespace slidal
