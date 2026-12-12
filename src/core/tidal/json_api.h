#pragma once

#include "json.h"

#include <simdjson.h>

#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace slidal::tidal
{

using IncludedMap = std::unordered_map<std::string, simdjson::dom::element>;

[[nodiscard]] IncludedMap build_included_map(simdjson::dom::element root);

[[nodiscard]] std::optional<simdjson::dom::element> resolve(const IncludedMap &map,
                                                            std::string_view type,
                                                            std::string_view id);

[[nodiscard]] std::optional<simdjson::dom::element> relationship_first(simdjson::dom::element resource,
                                                                       std::string_view relationship,
                                                                       const IncludedMap &map);

[[nodiscard]] std::string relationship_reference_id(simdjson::dom::element resource,
                                                    std::string_view relationship);

struct ArtworkFile {
    std::string href;
    int width{0};
};

struct AlbumArtwork {
    std::string poster;
    std::string animation;
};

[[nodiscard]] std::optional<AlbumArtwork> parse_album_artwork(simdjson::dom::element root);

[[nodiscard]] std::vector<ArtworkFile> artwork_files(simdjson::dom::element resource,
                                                     std::string_view relationship,
                                                     const IncludedMap &map);

[[nodiscard]] std::string cover_url(const std::vector<ArtworkFile> &files, int size);

[[nodiscard]] int iso_duration_seconds(std::string_view iso);

[[nodiscard]] std::int64_t iso_timestamp_seconds(std::string_view iso);

} // namespace slidal::tidal
