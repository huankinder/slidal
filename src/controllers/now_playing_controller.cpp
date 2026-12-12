#include "now_playing_controller.h"

#include "controllers/credits_controller.h"
#include "controllers/song_rows.h"
#include "core/tidal/routes.h"

#include <algorithm>
#include <iterator>

namespace slidal
{

NowPlayingController::NowPlayingController(tidal::TidalClient &client, CoverLoader &covers,
                                           slint::ComponentHandle<AppWindow> window)
    : client_(client), covers_(covers), window_(std::move(window))
{
    window_->global<ListeningView>().on_request_details([this](int id, const slint::SharedString &tab, bool retry) {
        request(id, tab == "credits", retry);
    });
}

void NowPlayingController::request(int id, bool credits, bool retry)
{
    auto &view = window_->global<ListeningView>();
    ++generation_;
    if (id != track_id_) {
        track_id_ = id;
        credits_ready_ = similar_ready_ = false;
        view.set_credits({});
        view.set_similar({});
    }
    view.set_failed(false);
    const bool ready = credits ? credits_ready_ : similar_ready_;
    view.set_loading(id > 0 && (retry || !ready));
    if (!view.get_loading())
        return;
    if (credits) {
        credits_ = {};
        load_credits({});
    } else {
        load_similar();
    }
}

void NowPlayingController::failed(std::uint64_t generation)
{
    if (generation != generation_)
        return;
    auto &view = window_->global<ListeningView>();
    view.set_loading(false);
    view.set_failed(true);
}

void NowPlayingController::load_credits(std::string cursor)
{
    tidal::Params params{{"include", "credits.artist"}};
    if (!cursor.empty())
        params.emplace_back("page[cursor]", cursor);
    client_.get_json<tidal::TrackCredits>(
        tidal::routes::track_credits(std::to_string(track_id_)), std::move(params), tidal::parse_track_credits,
        [this, generation = generation_, cursor = std::move(cursor)](tidal::TrackCredits page) {
            if (generation != generation_)
                return;
            std::move(page.credits.begin(), page.credits.end(), std::back_inserter(credits_.credits));
            if (!page.next_cursor.empty() && page.next_cursor != cursor) {
                load_credits(std::move(page.next_cursor));
                return;
            }
            auto &view = window_->global<ListeningView>();
            view.set_credits(credit_roles(credits_));
            credits_ready_ = true;
            view.set_loading(false);
        },
        [this, generation = generation_](const tidal::Error &) { failed(generation); });
}

void NowPlayingController::load_similar()
{
    tidal::Params params{{"include", "similarTracks,similarTracks.artists,similarTracks.albums,similarTracks.albums.coverArt"},
                         {"replaceMedia", "similarTracks"}};
    client_.get_json<tidal::PlaylistItemsPage>(
        tidal::routes::similar_tracks(std::to_string(track_id_)), std::move(params), tidal::parse_playlist_items,
        [this, generation = generation_](tidal::PlaylistItemsPage page) {
            if (generation != generation_)
                return;
            auto songs = std::make_shared<slint::VectorModel<Song>>();
            for (const auto &track : page.tracks) {
                if (track.id > 0 && track.id != track_id_)
                    songs->push_back(to_song(track));
            }
            attach_song_covers(covers_, songs, 0);
            auto &view = window_->global<ListeningView>();
            view.set_similar(songs);
            similar_ready_ = true;
            view.set_loading(false);
        },
        [this, generation = generation_](const tidal::Error &) { failed(generation); });
}

} // namespace slidal
