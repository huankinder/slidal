#include "equalizer_controller.h"
#include "core/audio/spectrum_analyzer.h"

#include <algorithm>
#include <charconv>
#include <chrono>
#include <cmath>
#include <numbers>

namespace slidal
{
namespace
{
// The editor and stored settings use the same five filter shapes.
constexpr std::array shapes{FilterShape::Bell, FilterShape::LowShelf, FilterShape::HighShelf,
                            FilterShape::LowCut, FilterShape::HighCut};

void append_point(std::string &path, int x, double db)
{
    path += std::to_string(x);
    path += ' ';
    // Keep subpixel heights when the 240-unit viewbox stretches to the window.
    char height[32];
    const auto result = std::to_chars(height, height + sizeof(height), 120 - 10 * db,
                                      std::chars_format::fixed, 3);
    path.append(height, result.ptr);
    path += ' ';
}
} // namespace

EqualizerController::EqualizerController(const EqualizerView &view, audio::AudioEngine &engine,
                                         SettingsStore &store)
    : view_(view), engine_(engine), store_(store), settings_(store.get().equalizer)
{
    std::vector<EqBandRow> rows;
    for (const auto &band : settings_.bands)
        rows.push_back({.hz = static_cast<float>(band.hz), .gain = static_cast<float>(band.gain_db),
                        .shape = shapes[static_cast<int>(band.shape)], .q = static_cast<float>(band.q),
                        .bypassed = band.bypassed, .slope = static_cast<float>(band.slope)});
    view_.set_bands(std::make_shared<slint::VectorModel<EqBandRow>>(std::move(rows)));
    view_.set_preamp(static_cast<float>(settings_.preamp_db));
    apply();
    view_.on_spectrum_toggled([this](bool open) {
        spectrum_open_ = open;
        refresh_spectrum();
    });
    view_.on_refresh_spectrum([this] { refresh_spectrum(); });
    view_.on_edited([this] {
        const auto rows = view_.get_bands();
        settings_.bands.clear();
        for (std::size_t i = 0; i < rows->row_count(); ++i) {
            const auto row = rows->row_data(i).value();
            const auto shape = std::find(shapes.begin(), shapes.end(), row.shape);
            settings_.bands.push_back({.shape = static_cast<audio::EqShape>(shape - shapes.begin()),
                                       .hz = row.hz, .gain_db = row.gain, .q = row.q,
                                       .slope = static_cast<int>(row.slope), .bypassed = row.bypassed});
        }
        settings_.preamp_db = view_.get_preamp();
        apply();
        save_timer_.start(slint::TimerMode::SingleShot, std::chrono::milliseconds(400),
                          [this] { store_.set_equalizer(settings_); });
    });
}

EqualizerController::~EqualizerController()
{
    if (analyzer_.joinable()) {
        analyzer_.request_stop();
        analyzer_.join();
    }
    engine_.set_spectrum_enabled(false);
    engine_.set_peak_meter_enabled(false);
    store_.set_equalizer(settings_);
}

void EqualizerController::refresh_spectrum()
{
    if (spectrum_open_ && curve_rate_ != engine_.output_rate())
        apply();

    view_.set_stream_rate(static_cast<int>(engine_.output_rate()));
    view_.set_device_rate(static_cast<int>(engine_.device_rate()));
    const bool active = spectrum_open_ && engine_.device_rate() &&
        engine_.state() == audio::AudioEngine::State::playing;
    refresh_meter(active);
    engine_.set_spectrum_enabled(active);

    const auto generation = engine_.spectrum_generation();
    if (displayed_generation_ != generation) {
        displayed_generation_ = generation;
        view_.set_pre_spectrum("");
        view_.set_spectrum("");
    }
    std::array<std::string, 2> paths;
    bool fresh;
    {
        std::lock_guard lock(spectrum_mutex_);
        if (analysis_active_ != active) {
            analysis_active_ = active;
            if (active)
                spectrum_ready_.notify_one();
        }
        fresh = path_generation_ == generation &&
            std::chrono::steady_clock::now() - path_time_ < std::chrono::milliseconds(160);
        if (fresh)
            paths.swap(paths_);
    }
    if (active && !analyzer_.joinable())
        analyzer_ = std::jthread([this](std::stop_token stop) { analyze(stop); });
    if (!active || !fresh)
        view_.set_pre_spectrum("");
    else if (!paths[0].empty())
        view_.set_pre_spectrum(slint::SharedString(paths[0]));
    if (!active || !fresh)
        view_.set_spectrum("");
    else if (!paths[1].empty())
        view_.set_spectrum(slint::SharedString(paths[1]));
}

void EqualizerController::refresh_meter(bool active)
{
    using namespace std::chrono;
    const auto now = steady_clock::now();
    const auto generation = engine_.playback_generation();
    const bool reset = active != meter_active_ || generation != meter_generation_;
    const auto peaks = engine_.take_output_peaks();
    engine_.set_peak_meter_enabled(active);

    if (reset) {
        meter_ = {};
        meter_active_ = active;
        meter_generation_ = generation;
    } else if (active) {
        const float fall = 26.f * duration<float>(now - meter_updated_).count();
        for (std::size_t i = 0; i < meter_.size(); ++i) {
            auto &channel = meter_[i];
            const float db = peaks[i] > 0 ? std::clamp(20.f * std::log10(peaks[i]), -60.f, 0.f) : -60.f;
            channel.level = std::max(db, channel.level - fall);
            if (db > channel.peak || (db == channel.peak && db > -60.f)) {
                channel.peak = db;
                channel.hold_until = now + milliseconds(750);
            } else if (now >= channel.hold_until) {
                channel.peak = std::max(channel.level, channel.peak - fall);
            }
            if (peaks[i] > 1.f)
                channel.over_until = now + seconds(2);
        }
    }
    meter_updated_ = now;
    EqMeter display{};
    display.left = meter_[0].level;
    display.right = meter_[1].level;
    display.left_peak = meter_[0].peak;
    display.right_peak = meter_[1].peak;
    display.left_over = now < meter_[0].over_until;
    display.right_over = now < meter_[1].over_until;
    view_.set_meter(display);
}

void EqualizerController::analyze(std::stop_token stop)
{
    using namespace std::chrono;
    auto traces = std::make_unique<std::array<audio::SpectrumAnalyzer, 2>>();
    std::array<float, 8192 * 4> pcm;
    std::uint64_t generation = 0;
    auto last_frame = steady_clock::now();
    auto next_frame = last_frame;
    while (!stop.stop_requested()) {
        {
            std::unique_lock lock(spectrum_mutex_);
            if (!analysis_active_) {
                if (!spectrum_ready_.wait(lock, stop, [this] { return analysis_active_; }))
                    return;
                last_frame = steady_clock::now();
                next_frame = last_frame;
            }
        }
        const auto current_generation = engine_.spectrum_generation();
        if (generation != current_generation) {
            for (auto &trace : *traces)
                trace.reset();
            generation = current_generation;
        }

        const auto now = steady_clock::now();
        for (auto &trace : *traces)
            trace.configure(engine_.output_rate());
        const auto frames = engine_.read_spectrum(pcm);
        if (frames && generation == engine_.spectrum_generation()) {
            std::array<std::string, 2> paths;
            for (std::size_t trace = 0; trace < traces->size(); ++trace) {
                for (std::size_t i = 0; i < frames; ++i)
                    (*traces)[trace].append(pcm[4 * i + 2 * trace], pcm[4 * i + 2 * trace + 1]);
                paths[trace] = (*traces)[trace].path(duration<double>(now - last_frame).count());
            }
            if (!paths[0].empty())
                paths[0] += "V240 H0 Z";
            last_frame = now;
            std::lock_guard lock(spectrum_mutex_);
            paths_ = std::move(paths);
            path_generation_ = generation;
            path_time_ = now;
        }
        next_frame = std::max(next_frame + milliseconds(20), steady_clock::now());
        std::this_thread::sleep_until(next_frame);
    }
}

void EqualizerController::apply()
{
    const double rate = engine_.output_rate();
    curve_rate_ = rate;
    const auto plan = audio::design_equalizer(settings_, rate);
    engine_.set_equalizer(settings_);

    std::vector<std::string> paths(settings_.bands.size(), "M");
    std::string total = "M";
    constexpr int plot_width = 1000;
    for (int x = 0; x <= plot_width; ++x) {
        const double fraction = static_cast<double>(x) / plot_width;
        const double hz = 20 * std::pow(1000., fraction);
        const auto z = std::polar(1., -2 * std::numbers::pi * std::min(hz / rate, 0.49999));
        double sum = settings_.preamp_db;
        int section = 0;
        for (std::size_t band = 0; band < paths.size(); ++band) {
            double db = 0;
            while (section < plan.band_ends[band])
                db += plan.sections[section++].magnitude_db(z);
            append_point(paths[band], x, db);
            sum += db;
        }
        append_point(total, x, sum);
    }
    std::vector<slint::SharedString> curves(paths.begin(), paths.end());
    view_.set_curves(std::make_shared<slint::VectorModel<slint::SharedString>>(std::move(curves)));
    view_.set_total_curve(slint::SharedString(total));
}

} // namespace slidal
