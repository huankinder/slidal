#include "radio_controller.h"

#include "controllers/ui_error.h"

#include "controllers/song_rows.h"
#include "core/tidal/json_api.h"
#include "core/tidal/models.h"
#include "core/tidal/radio.h"
#include "core/tidal/routes.h"

#include <algorithm>
#include <charconv>
#include <utility>

namespace slidal
{

namespace
{

constexpr int k_mix_cover_size = 640;

} // namespace

RadioController::RadioController(tidal::TidalClient &client, tidal::FavoritesService &favorites,
                                 CoverLoader &covers, slint::ComponentHandle<AppWindow> window)
    : client_(client), favorites_(favorites), covers_(covers), window_(std::move(window))
{
}

std::string RadioController::track_radio_param(const Song &song)
{
    if (song.track.id == 0 || song.track.is_video)
        return {};
    int fallback_artist_id = 0;
    if (song.track.artists)
        if (const auto artist = song.track.artists->row_data(0))
            fallback_artist_id = artist->id;
    return "t:" + std::to_string(song.track.id) + ":" + std::to_string(fallback_artist_id);
}

std::string RadioController::artist_radio_param(const slint::SharedString &artist_id)
{
    const std::string id{artist_id};
    if (id.empty())
        return {};
    return "a:" + id;
}

void RadioController::open(const std::string &param, const std::string &source_title, int album_id)
{
    if (param.starts_with("a:")) {
        seed_ = Seed{.artist = true, .id = param.substr(2), .title = source_title};
    } else if (param.starts_with("m:")) {
        const std::string mix_id = param.substr(2);
        if (mix_id.empty())
            return;
        seed_ = Seed{.mix = true, .id = mix_id};
    } else if (param.starts_with("t:")) {
        const std::string_view rest = std::string_view{param}.substr(2);
        const auto split = rest.find(':');
        if (split == std::string_view::npos)
            return;
        int fallback_artist_id = 0;
        std::from_chars(rest.data() + split + 1, rest.data() + rest.size(), fallback_artist_id);
        seed_ = Seed{.id = std::string{rest.substr(0, split)}, .fallback_artist_id = fallback_artist_id,
                     .title = source_title, .album_id = album_id};
    } else {
        return;
    }
    start_load();
}

void RadioController::retry()
{
    if (seed_)
        start_load();
}

void RadioController::start_load()
{
    songs_.reset();
    ++generation_;
    const std::uint64_t generation = generation_;

    auto &view = window_->global<RadioView>();
    view.invoke_clear();
    view.set_source_title(slint::SharedString{seed_->title});
    view.set_source_kind(seed_->mix ? MediaKind::Mix : seed_->artist ? MediaKind::Artist : MediaKind::Track);
    view.set_loading(true);
    window_->global<Navigation>().set_page(NavPage::Radio);

    if (seed_->mix) {
        load_mix(seed_->id, generation);
        return;
    }

    tidal::fetch_radio_mix(
        client_, seed_->artist, seed_->id, seed_->fallback_artist_id,
        [this, generation](const std::string &mix_id) { load_mix(mix_id, generation); },
        [this, generation](const tidal::Error &error) { fail(error, generation); });
}

void RadioController::load_mix(const std::string &mix_id, std::uint64_t generation)
{
    if (generation != generation_)
        return;

    auto &view = window_->global<RadioView>();
    view.set_mix_id(slint::SharedString{mix_id});
    refresh_favorite();
    songs_ = std::make_shared<slint::VectorModel<Song>>();
    view.set_songs(songs_);
    const auto duration = std::make_shared<int>(0);

    client_.get_json<tidal::Playlist>(
        tidal::routes::playlist(mix_id), tidal::Params{{"include", "coverArt"}},
        tidal::parse_playlist_detail,
        [this, generation](tidal::Playlist playlist) {
            if (generation != generation_)
                return;
            auto &view = window_->global<RadioView>();
            view.set_title(slint::SharedString{playlist.title});
            view.set_subtitle(slint::SharedString{playlist.description});
            const std::string cover = tidal::cover_url(playlist.cover, k_mix_cover_size);
            view.set_cover(covers_.get(cover));
            if (!cover.empty() && covers_.get(cover).size().width == 0)
                covers_.when_ready(cover,
                                   [this, generation](slint::Image image) {
                                       if (generation == generation_)
                                           window_->global<RadioView>().set_cover(
                                               std::move(image));
                                   });
        },
        [this, generation](const tidal::Error &) {});

    load_items_page(mix_id, {}, generation, songs_, duration);
}

void RadioController::load_items_page(const std::string &mix_id, std::string cursor,
                                      std::uint64_t generation,
                                      const std::shared_ptr<slint::VectorModel<Song>> &model,
                                      const std::shared_ptr<int> &duration)
{
    if (generation != generation_)
        return;

    tidal::fetch_radio_page(
        client_, mix_id, std::move(cursor),
        [this, mix_id, generation, model, duration](tidal::PlaylistItemsPage page) {
            if (generation != generation_)
                return;
            const std::size_t first_row = model->row_count();
            for (const auto &track : page.tracks) {
                const auto kind = track.is_video ? tidal::fav_kind::video : tidal::fav_kind::track;
                model->push_back(to_song(track, favorites_.is_favorite(kind, std::to_string(track.id))));
                *duration += std::max(track.duration, 0);
            }
            attach_song_covers(covers_, model, first_row);
            auto &view = window_->global<RadioView>();
            view.set_duration_seconds(*duration);
            view.set_loading(false);
            if (page.next_cursor.empty())
                view.set_complete(true);
            else
                load_items_page(mix_id, std::move(page.next_cursor), generation, model, duration);
        },
        [this, generation](const tidal::Error &error) { fail(error, generation); });
}

void RadioController::clear()
{
    ++generation_;
    seed_.reset();
    songs_.reset();
    window_->global<RadioView>().invoke_clear();
}

void RadioController::set_song_favorite(int track_id, bool favorite, bool is_video)
{
    if (songs_)
        apply_track_favorite(*songs_, track_id, favorite, is_video);
}

void RadioController::refresh_favorites(tidal::fav_kind kind)
{
    if (kind == tidal::fav_kind::playlist)
        refresh_favorite();
    else if (songs_)
        seed_track_favorites(*songs_, favorites_, kind);
}

void RadioController::refresh_favorite()
{
    auto &view = window_->global<RadioView>();
    const auto mix_id = view.get_mix_id();
    if (mix_id.empty())
        return;
    view.set_is_favorite(favorites_.is_favorite(tidal::fav_kind::playlist, mix_id));
}

void RadioController::fail(const tidal::Error &error, std::uint64_t generation)
{
    if (generation != generation_)
        return;
    auto &view = window_->global<RadioView>();
    view.set_loading(false);
    if (error.code == "no-radio") {
        view.set_error(window_->global<UiMessages>().invoke_no_radio_available());
        return;
    }
    view.set_error(ui_error(window_, error.message,
                         window_->global<UiMessages>().invoke_could_not_load_radio()));
}

} // namespace slidal
