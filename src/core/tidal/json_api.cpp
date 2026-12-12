#include "json_api.h"
#include "url_policy.h"

#include <ada.h>
#include <date.h>

#include <chrono>
#include <sstream>
#include <utility>

namespace slidal::tidal
{

IncludedMap build_included_map(simdjson::dom::element root)
{
    IncludedMap map;
    if (auto included = json::array(root, "included")) {
        for (auto item : *included) {
            const std::string type = json::str(item, "type");
            const std::string id = json::str(item, "id");
            if (!type.empty() && !id.empty())
                map.emplace(type + ':' + id, item);
        }
    }
    return map;
}

std::optional<simdjson::dom::element> resolve(const IncludedMap &map, std::string_view type,
                                              std::string_view id)
{
    const auto found = map.find(std::string{type} + ':' + std::string{id});
    if (found == map.end())
        return std::nullopt;
    return found->second;
}

std::optional<simdjson::dom::element> relationship_first(simdjson::dom::element resource,
                                                         std::string_view relationship,
                                                         const IncludedMap &map)
{
    const auto relationships = json::field(resource, "relationships");
    if (!relationships)
        return std::nullopt;
    const auto relation = json::field(*relationships, relationship);
    if (!relation)
        return std::nullopt;
    const auto data = json::field(*relation, "data");
    if (!data)
        return std::nullopt;
    simdjson::dom::element reference;
    if (data->is_array()) {
        const auto items = json::first(*data);
        if (!items)
            return std::nullopt;
        reference = *items;
    } else {
        reference = *data;
    }
    return resolve(map, json::str(reference, "type"), json::str(reference, "id"));
}

std::string relationship_reference_id(simdjson::dom::element resource,
                                      std::string_view relationship)
{
    const auto relationships = json::field(resource, "relationships");
    if (!relationships)
        return {};
    const auto relation = json::field(*relationships, relationship);
    if (!relation)
        return {};
    const auto data = json::array(*relation, "data");
    if (!data)
        return {};
    const auto reference = json::first(*data);
    if (!reference)
        return {};
    return json::str(*reference, "id");
}

namespace
{

std::vector<ArtworkFile> select_artwork(simdjson::dom::element resource,
                                        std::string_view relationship, const IncludedMap &map, bool animation)
{
    std::vector<ArtworkFile> files;
    const auto relations = json::field(resource, "relationships");
    if (!relations)
        return files;
    const auto relation = json::field(*relations, relationship);
    if (!relation)
        return files;
    const auto data = json::field(*relation, "data");
    if (!data)
        return files;
    auto append = [&](simdjson::dom::element ref) {
        const auto artwork = resolve(map, json::str(ref, "type"), json::str(ref, "id"));
        if (!artwork)
            return;
        const auto attributes = json::field(*artwork, "attributes");
        if (!attributes)
            return;
        const bool video = json::str(*attributes, "mediaType") == "VIDEO";
        const auto entries = json::array(*attributes, "files");
        if (!entries)
            return;
        for (auto entry : *entries) {
            const auto type = json::str(entry, "type");
            if (animation != (video || type.starts_with("video/")))
                continue;
            ArtworkFile file;
            file.href = json::str(entry, "href");
            if (file.href.empty())
                continue;
            if (const auto meta = json::field(entry, "meta")) {
                file.width = static_cast<int>(json::integer(*meta, "width"));
                if (animation && json::integer(*meta, "height", file.width) != file.width)
                    continue;
            }
            files.push_back(std::move(file));
        }
    };
    if (auto refs = json::array(*relation, "data")) {
        for (auto ref : *refs) {
            append(ref);
            if (!files.empty())
                break;
        }
    } else {
        append(*data);
    }
    return files;
}

} // namespace

std::vector<ArtworkFile> artwork_files(simdjson::dom::element resource,
                                       std::string_view relationship, const IncludedMap &map)
{
    return select_artwork(resource, relationship, map, false);
}

std::optional<AlbumArtwork> parse_album_artwork(simdjson::dom::element root)
{
    const auto album = json::field(root, "data");
    if (!album || !album->is_object())
        return std::nullopt;
    const auto included = build_included_map(root);
    return AlbumArtwork{cover_url(artwork_files(*album, "coverArt", included), 1280),
                        cover_url(select_artwork(*album, "coverArt", included, true), 1280)};
}

std::string cover_url(const std::vector<ArtworkFile> &files, int size)
{
    const ArtworkFile *smallest_fit = nullptr;
    const ArtworkFile *largest = nullptr;
    const ArtworkFile *first = nullptr;

    for (const auto &file : files) {
        if (file.href.empty())
            continue;
        auto url = ada::parse<ada::url_aggregator>(file.href);
        if (!url || !is_trusted_tidal_url(*url))
            continue;

        if (!first)
            first = &file;
        if (file.width <= 0)
            continue;
        if (!largest || file.width > largest->width)
            largest = &file;
        if (file.width >= size && (!smallest_fit || file.width < smallest_fit->width))
            smallest_fit = &file;
    }

    if (smallest_fit)
        return smallest_fit->href;
    if (largest)
        return largest->href;
    return first ? first->href : std::string{};
}

int iso_duration_seconds(std::string_view iso)
{
    if (iso.size() < 2 || iso[0] != 'P' || iso[1] != 'T')
        return 0;

    int hours = 0, minutes = 0, seconds = 0;
    std::size_t index = 2;
    while (index < iso.size()) {
        int value = 0;
        bool digits = false;
        while (index < iso.size() && iso[index] >= '0' && iso[index] <= '9') {
            value = value * 10 + (iso[index] - '0');
            ++index;
            digits = true;
        }
        if (!digits || index >= iso.size())
            break;

        switch (iso[index++]) {
        case 'H':
            hours = value;
            break;
        case 'M':
            minutes = value;
            break;
        case 'S':
            seconds = value;
            break;
        default:
            break;
        }
    }
    return hours * 3600 + minutes * 60 + seconds;
}

std::int64_t iso_timestamp_seconds(std::string_view iso)
{
    // %z rejects "Z", while %Z accepts it but silently ignores numeric offsets. Order matters.
    for (const char *format : {"%Y-%m-%dT%H:%M:%S%z", "%Y-%m-%dT%H:%M:%S%Z"}) {
        std::chrono::sys_time<std::chrono::microseconds> instant{};
        std::istringstream stream{std::string{iso}};
        date::from_stream(stream, format, instant);
        if (!stream.fail())
            return std::chrono::duration_cast<std::chrono::seconds>(instant.time_since_epoch())
                .count();
    }
    return 0;
}

} // namespace slidal::tidal
