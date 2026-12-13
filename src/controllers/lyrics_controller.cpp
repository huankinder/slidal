#include "lyrics_controller.h"

#include "core/tidal/routes.h"

#include <algorithm>
#include <utility>

namespace slidal
{

namespace
{

constexpr std::int64_t k_scrub_back_ms = -100;
constexpr std::int64_t k_scrub_forward_ms = 1000;

} // namespace

LyricsController::LyricsController(tidal::TidalClient &client,
                                   slint::ComponentHandle<AppWindow> window)
    : client_(client), window_(std::move(window))
{
    auto &lyrics = window_->global<Lyrics>();
    lyrics.set_lines(model_);
    lyrics.on_retry([this] {
        const auto &view = window_->global<Lyrics>();
        const int id = current_track_id();
        if (id > 0 && !view.get_loading() && !view.get_error().empty())
            fetch(id);
    });
    lyrics.on_toggled(
        [this] {
            if (!window_->global<Lyrics>().get_visible())
                return;
            const int track_id = current_track_id();
            if (track_id != 0 && track_id != applied_id_)
                fetch(track_id);
        });
}

int LyricsController::current_track_id() const
{
    return window_->global<Player>().get_current_track().id;
}

void LyricsController::on_track_changed(int track_id)
{
    reset();
    applied_id_ = 0;
    if (window_->global<Lyrics>().get_visible() && track_id != 0)
        fetch(track_id);
}

void LyricsController::set_position(std::int64_t position_ms)
{
    if (lines_.empty()) {
        last_position_.reset();
        return;
    }

    auto &lyrics = window_->global<Lyrics>();
    const std::int64_t now = position_ms + lyrics.get_offset_ms();

    std::int64_t index = active_;
    if (!last_position_ || now - *last_position_ < k_scrub_back_ms || now - *last_position_ > k_scrub_forward_ms) {
        index = -1;
        for (std::size_t i = 0; i < lines_.size(); ++i) {
            if (lines_[i].is_gap || lines_[i].time_ms > now)
                continue;
            index = static_cast<std::int64_t>(i);
        }
    } else {
        for (std::size_t i = static_cast<std::size_t>(std::max<std::int64_t>(active_ + 1, 0));
             i < lines_.size(); ++i) {
            if (lines_[i].is_gap)
                continue;
            if (lines_[i].time_ms > now)
                break;
            index = static_cast<std::int64_t>(i);
        }
    }
    last_position_ = now;

    if (index == active_)
        return;
    active_ = index;
    lyrics.set_active_index(static_cast<int>(index));
}

void LyricsController::reset()
{
    lines_.clear();
    active_ = -1;
    last_position_.reset();
    model_->set_vector({});
    auto &lyrics = window_->global<Lyrics>();
    lyrics.set_active_index(-1);
    lyrics.set_error({});
}

void LyricsController::fetch(int track_id)
{
    applied_id_ = track_id;
    ++generation_;
    const std::uint64_t generation = generation_;

    auto &lyrics = window_->global<Lyrics>();
    lyrics.set_loading(true);
    lyrics.set_error({});

    if (const auto cached = cache_.find(track_id); cached != cache_.end()) {
        apply(cached->second);
        return;
    }

    client_.get_json<tidal::Lyrics>(
        tidal::routes::track_lyrics(std::to_string(track_id)), {{"include", "lyrics"}},
        [](simdjson::dom::element root) { return std::optional<tidal::Lyrics>{tidal::parse_lyrics_response(root)}; },
        [this, generation, track_id](tidal::Lyrics value) {
            if (generation_ != generation || applied_id_ != track_id)
                return;
            cache_.insert_or_assign(track_id, value);
            apply(std::move(value));
        },
        [this, generation, track_id](tidal::Error error) {
            if (generation_ != generation || applied_id_ != track_id)
                return;
            auto &ui = window_->global<Lyrics>();
            ui.set_loading(false);
            if (error.status == 404) {
                cache_.insert_or_assign(track_id, tidal::Lyrics{});
                return;
            }
            ui.set_error(window_->global<UiMessages>().invoke_couldnt_load_lyrics());
        });
}

void LyricsController::apply(tidal::Lyrics lyrics)
{
    lines_ = std::move(lyrics.lines);

    std::vector<LyricRow> rows;
    rows.reserve(lines_.size());
    for (const tidal::LyricLine &line : lines_)
        rows.push_back(LyricRow{static_cast<int>(line.time_ms), slint::SharedString{line.text},
                                line.is_gap});

    active_ = -1;
    last_position_.reset();

    auto &ui = window_->global<Lyrics>();
    model_->set_vector(std::move(rows));
    ui.set_right_to_left(lyrics.right_to_left);
    ui.set_loading(false);
    ui.set_error({});
    ui.set_active_index(-1);
}

} // namespace slidal
