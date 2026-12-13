#include "home_feed.h"

#include <ada.h>
#include <algorithm>

namespace slidal::tidal
{
namespace
{
using Element = simdjson::dom::element;

std::string identifier(Element data, std::string_view field = "id")
{
    auto text = json::str(data, field);
    if (!text.empty())
        return text;
    const auto id = json::integer(data, field);
    return id > 0 ? std::to_string(id) : std::string{};
}

std::string nested_text(Element object, std::string_view key)
{
    const auto child = json::field(object, key);
    return child ? json::str(*child, "text") : std::string{};
}

std::vector<ArtworkFile> artwork(std::string id)
{
    if (id.empty())
        return {};
    if (id.starts_with("https://"))
        return {{std::move(id), 0}};
    if (id.find_first_not_of("0123456789abcdefABCDEF-") != std::string::npos)
        return {};
    std::replace(id.begin(), id.end(), '-', '/');
    return {{"https://resources.tidal.com/images/" + id + "/320x320.jpg", 320}};
}

std::optional<DynamicItem> home_item(Element item)
{
    const auto data = json::field(item, "data");
    if (!data || !data->is_object())
        return std::nullopt;
    return parse_media_item(json::str(item, "type"), *data);
}
} // namespace

std::optional<DynamicItem> parse_media_item(std::string_view type, simdjson::dom::element object)
{
    DynamicItem result;
    auto &card = result.card;
    card.id = identifier(object);
    card.title = json::str(object, "title");
    card.is_explicit = json::boolean(object, "explicit");
    card.duration = static_cast<int>(json::integer(object, "duration", -1));
    if (type == "ARTIST") {
        card.kind = MediaCardKind::artist;
        card.title = json::str(object, "name");
        card.cover = artwork(json::str(object, "picture"));
        if (card.cover.empty())
            card.cover = artwork(json::str(object, "selectedAlbumCoverFallback"));
    } else if (type == "PLAYLIST") {
        card.kind = MediaCardKind::playlist;
        card.id = json::str(object, "uuid", card.id);
        auto cover = json::str(object, "squareImage");
        if (cover.empty())
            cover = json::str(object, "image");
        card.cover = artwork(std::move(cover));
        card.item_count = static_cast<int>(json::integer(object, "numberOfTracks", -1));
        card.owner_id = identifier(object, "userId");
        if (const auto creator = json::field(object, "creator")) {
            if (card.owner_id.empty())
                card.owner_id = identifier(*creator);
            card.subtitle = json::str(*creator, "name");
        }
        if (card.subtitle.empty() && json::str(object, "type") == "EDITORIAL")
            card.subtitle = "TIDAL";
    } else if (type == "MIX") {
        card.kind = MediaCardKind::mix;
        card.title = nested_text(object, "titleTextInfo");
        card.subtitle = nested_text(object, "shortSubtitleTextInfo");
        if (card.subtitle.empty())
            card.subtitle = nested_text(object, "subtitleTextInfo");
        if (const auto images = json::array(object, "mixImages")) {
            for (auto image : *images)
                card.cover.push_back({json::str(image, "url"), static_cast<int>(json::integer(image, "width"))});
        }
        if (card.title.empty()) {
            card.title = json::str(object, "title");
            card.subtitle = json::str(object, "shortSubtitle", json::str(object, "subTitle"));
            if (auto images = json::field(object, "images")) {
                if (auto thumbnail = json::field(*images, "SMALL"))
                    card.cover = artwork(json::str(*thumbnail, "url"));
            }
        }
    } else if (type == "ALBUM" || type == "TRACK" || type == "VIDEO") {
        if (auto artists = json::array(object, "artists")) {
            for (auto artist : *artists) {
                auto name = json::str(artist, "name");
                if (name.empty())
                    continue;
                const auto id = static_cast<int>(json::integer(artist, "id"));
                if (card.artist_names.empty())
                    card.artist_id = id;
                else
                    card.subtitle += ", ";
                card.subtitle += name;
                card.artist_names.push_back(name);
                card.release_artists.push_back({id, std::move(name)});
            }
        }
        card.cover = artwork(json::str(object, "cover"));
        if (type == "ALBUM") {
            card.kind = MediaCardKind::album;
            card.album_type = json::str(object, "type");
            card.release_date = json::str(object, "releaseDate");
            card.item_count = static_cast<int>(json::integer(object, "numberOfTracks", -1));
        } else if (type == "VIDEO") {
            card.kind = MediaCardKind::video;
            card.cover = artwork(json::str(object, "imageId"));
        } else {
            result.is_track = true;
            auto &track = result.track;
            track.id = static_cast<int>(json::integer(object, "id"));
            if (track.id <= 0)
                return std::nullopt;
            track.title = card.title;
            track.version = json::str(object, "version");
            track.artists = card.release_artists;
            track.duration = std::max(0, card.duration);
            track.track_number = static_cast<int>(json::integer(object, "trackNumber"));
            track.explicit_rating = json::optional_boolean(object, "explicit");
            track.isrc = json::str(object, "isrc");
            track.is_uploaded = json::boolean(object, "upload") || track.isrc.starts_with("UPL");
            if (const auto album = json::field(object, "album")) {
                track.album_id = static_cast<int>(json::integer(*album, "id"));
                track.album = json::str(*album, "title");
                card.cover = artwork(json::str(*album, "cover"));
            }
            if (const auto modes = json::array(object, "audioModes")) {
                for (auto mode : *modes) {
                    std::string_view value;
                    if (!mode.get_string().get(value) && value == "DOLBY_ATMOS")
                        track.is_dolby_atmos = true;
                }
            }
            track.cover = card.cover;
            card.kind = MediaCardKind::track;
            if (!track.version.empty())
                card.title += " (" + track.version + ")";
        }
    } else {
        return std::nullopt;
    }
    if (card.id.empty() || card.title.empty())
        return std::nullopt;
    return result;
}

namespace
{
void read_link(HomeSection &section, std::string_view url)
{
    if (url.empty())
        return;
    const auto query = url.find('?');
    if (url.substr(0, query) != "home/pages/" + section.id + "/view-all")
        return;
    section.link.section = section.id;
    if (query == url.npos)
        return;
    ada::url_search_params params{url.substr(query)};
    for (const auto *key : {"itemId", "rankingToken"}) {
        if (const auto value = params.get(key)) {
            section.link.params.emplace_back(key, *value);
            if (section.category == "BASED_ON_YOUR_INTERESTS" && std::string_view{key} == "itemId") {
                section.source_key = "genre:" + std::string{*value};
                section.source_label = section.title.substr(0, section.title.find(" & more"));
            }
        }
    }
}
} // namespace

Route home_route(const HomeLink &link)
{
    return {"https://api.tidal.com/v2/",
            link.section.empty() ? "home/feed/static" : "home/pages/" + link.section + "/view-all",
            "application/json", true, {{"x-tidal-client-version", std::string{config::client_version}}}};
}

Params home_params(std::string locale, const std::string &country, const std::string &refresh_id)
{
    std::replace(locale.begin(), locale.end(), '-', '_');
    Params params{{"platform", "DESKTOP"}, {"deviceType", "DESKTOP"}, {"locale", std::move(locale)},
                  {"countryCode", country}};
    if (!refresh_id.empty())
        params.emplace_back("refreshId", refresh_id);
    return params;
}

std::optional<HomeItems> parse_home_items(Element root)
{
    const auto items = json::array(root, "items");
    if (!items)
        return std::nullopt;
    HomeItems result;
    result.received = items->size();
    for (auto entry : *items)
        if (auto item = home_item(entry))
            result.items.push_back(std::move(*item));
    return result;
}

std::optional<HomeFeed> parse_home_feed(Element root)
{
    const auto modules = json::array(root, "items");
    if (!modules)
        return std::nullopt;
    HomeFeed feed;
    if (auto page = json::field(root, "page"))
        feed.cursor = json::str(*page, "cursor");
    for (auto module : *modules) {
        HomeSection section;
        section.id = json::str(module, "moduleId");
        section.title = json::str(module, "title");
        if (section.id.empty() || section.id.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_-") != std::string::npos)
            continue;
        const auto type = json::str(module, "type");
        section.shortcuts = type == "SHORTCUT_LIST" || section.id == "SHORTCUT_LIST";
        section.compact = type == "COMPACT_GRID_CARD" || type == "TRACK_LIST" || section.shortcuts;
        section.category = section.id;
        if (section.id.starts_with("BASED_ON_YOUR_INTERESTS_"))
            section.category = "BASED_ON_YOUR_INTERESTS";
        if (section.id.starts_with("BECAUSE_YOU_LISTENED_TO_"))
            section.category = "BECAUSE_YOU_LISTENED_TO";
        if (section.title == "Uploads for purchase")
            section.category = "UPLOADS_FOR_PURCHASE";
        read_link(section, json::str(module, "viewAll"));
        if (const auto header = json::field(module, "header")) {
            if (auto context = home_item(*header)) {
                section.source_prefix = section.title;
                section.source_key = json::str(*header, "type") + ":" + context->card.id;
                section.source_label = context->card.title;
                section.source = std::move(context);
                if (!section.title.empty())
                    section.title += " ";
                section.title += section.source_label;
            }
        }
        auto items = parse_home_items(module);
        if (!items || (items->items.empty() && !section.shortcuts))
            continue;
        section.items = std::move(items->items);
        feed.sections.push_back(std::move(section));
    }
    return feed;
}
} // namespace slidal::tidal
