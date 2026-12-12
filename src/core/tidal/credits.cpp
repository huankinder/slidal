#include "credits.h"

#include "models.h"

namespace slidal::tidal
{

namespace
{

bool read_credits(simdjson::dom::element root, const IncludedMap &included, TrackCredits &track)
{
    const auto data = json::array(root, "data");
    if (!data)
        return false;

    for (auto reference : *data) {
        const auto credit = resolve(included, json::str(reference, "type"), json::str(reference, "id"));
        if (!credit)
            return false;
        const auto attributes = json::field(*credit, "attributes");
        if (!attributes)
            return false;
        auto name = json::str(*attributes, "name");
        if (name.empty())
            return false;
        std::string artist_id;
        if (auto relationships = json::field(*credit, "relationships"))
            if (auto artist = json::field(*relationships, "artist"))
                if (auto data = json::field(*artist, "data"); data && json::str(*data, "type") == "artists")
                    artist_id = json::str(*data, "id");
        track.credits.push_back({std::move(name), json::str(*attributes, "role"), std::move(artist_id)});
    }

    track.next_cursor = next_page_cursor(root);
    return true;
}

}

std::optional<TrackCredits> parse_track_credits(simdjson::dom::element root)
{
    TrackCredits track;
    if (!read_credits(root, build_included_map(root), track))
        return std::nullopt;
    return track;
}

std::optional<CreditsPage> parse_album_credits(simdjson::dom::element root)
{
    const auto data = json::array(root, "data");
    if (!data)
        return std::nullopt;

    CreditsPage page;
    const auto included = build_included_map(root);
    for (auto reference : *data) {
        if (json::str(reference, "type") != "tracks")
            continue;

        TrackCredits track;
        track.id = json::str(reference, "id");
        auto resource = resolve(included, "tracks", track.id);
        if (!resource && json::field(reference, "attributes"))
            resource = reference;
        if (!resource)
            return std::nullopt;

        if (const auto meta = json::field(reference, "meta")) {
            track.disc = static_cast<int>(json::integer(*meta, "volumeNumber"));
            track.number = static_cast<int>(json::integer(*meta, "trackNumber"));
        }
        if (const auto attributes = json::field(*resource, "attributes"))
            track.title = json::str(*attributes, "title", "Track");

        if (const auto relationships = json::field(*resource, "relationships")) {
            if (const auto credits = json::field(*relationships, "credits")) {
                if (!read_credits(*credits, included, track))
                    return std::nullopt;
            }
        }
        page.tracks.push_back(std::move(track));
    }

    page.next_cursor = next_page_cursor(root);
    return page;
}

}
