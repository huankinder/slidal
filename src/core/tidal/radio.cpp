#include "radio.h"

#include "routes.h"

#include <utility>

namespace slidal::tidal
{

void fetch_radio_page(TidalClient &client, const std::string &mix_id, std::string cursor,
                      std::function<void(PlaylistItemsPage)> on_page,
                      std::function<void(const Error &)> on_error)
{
    auto params = item_page_params("items,items.artists,items.albums,items.albums.coverArt", std::move(cursor),
                                   ItemIds::playable);

    client.get_json<PlaylistItemsPage>(
        routes::playlist_items(mix_id), std::move(params), parse_playlist_items,
        [on_page = std::move(on_page)](PlaylistItemsPage page) mutable { on_page(std::move(page)); },
        std::move(on_error));
}

void fetch_radio_mix(TidalClient &client, bool artist_seed, const std::string &seed_id,
                     int fallback_artist_id,
                     std::function<void(const std::string &mix_id)> on_mix_id,
                     std::function<void(const Error &)> on_error)
{
    const auto handlers = std::make_shared<
        std::pair<std::function<void(const std::string &)>, std::function<void(const Error &)>>>(
        std::move(on_mix_id), std::move(on_error));

    // An empty mix id means the seed has no generated mix: track seeds fall
    // back to their artist's mix, anything else reports "no-radio".
    const auto deliver = [client = &client, handlers, artist_seed, fallback_artist_id](
                             std::string mix_id, const Error &error) {
        if (!mix_id.empty()) {
            handlers->first(mix_id);
            return;
        }
        if (!artist_seed && fallback_artist_id != 0) {
            client->get_json<std::string>(
                routes::artist_radio(std::to_string(fallback_artist_id)), {},
                parse_radio_playlist_id,
                [handlers](std::string fallback_mix) {
                    if (fallback_mix.empty())
                        handlers->second(Error{0, "no-radio", ""});
                    else
                        handlers->first(fallback_mix);
                },
                [handlers](const Error &fallback_error) { handlers->second(fallback_error); });
            return;
        }
        handlers->second(Error{0, "no-radio", ""});
    };

    client.get_json<std::string>(
        artist_seed ? routes::artist_radio(seed_id) : routes::track_radio(seed_id), {},
        parse_radio_playlist_id,
        [deliver](std::string mix_id) { deliver(std::move(mix_id), Error{}); },
        [deliver](const Error &error) { deliver({}, error); });
}

void fetch_radio_tracks(TidalClient &client, bool artist_seed, const std::string &seed_id,
                        int fallback_artist_id,
                        std::function<void(std::vector<Track>)> on_tracks,
                        std::function<void(const Error &)> on_error)
{
    fetch_radio_mix(client, artist_seed, seed_id, fallback_artist_id, [&client, on_tracks = std::move(on_tracks), on_error = std::move(on_error)](const std::string &mix_id) mutable { fetch_radio_page(client, mix_id, {}, [on_tracks = std::move(on_tracks)](PlaylistItemsPage page) mutable { on_tracks(std::move(page.tracks)); }, std::move(on_error)); }, std::move(on_error));
}

} // namespace slidal::tidal
