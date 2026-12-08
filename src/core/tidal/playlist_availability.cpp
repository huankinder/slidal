#include "playlist_availability.h"

#include <algorithm>
#include <chrono>
#include <cmath>

namespace slidal::tidal
{
namespace
{

std::optional<bool> stream_permission(simdjson::dom::element attributes, std::string_view field)
{
    const auto usages = json::array(attributes, field);
    if (!usages)
        return std::nullopt;
    bool unknown_usage = false;
    for (auto usage : *usages) {
        std::string_view value;
        if (usage.get_string().get(value) == simdjson::SUCCESS && value == "STREAM")
            return true;
        if (value != "DJ" && value != "STEM" && value != "DOWNLOAD")
            unknown_usage = true;
    }
    return unknown_usage ? std::nullopt : std::optional{false};
}

bool valid_isrc(std::string_view code)
{
    if (code.size() != 12)
        return false;
    for (size_t i = 0; i < code.size(); ++i) {
        const bool letter = code[i] >= 'A' && code[i] <= 'Z';
        const bool digit = code[i] >= '0' && code[i] <= '9';
        if ((i < 2 && !letter) || (i >= 5 && !digit) || (!letter && !digit))
            return false;
    }
    return true;
}

CatalogueRecording read_recording(simdjson::dom::element resource, const IncludedMap &included)
{
    CatalogueRecording result;
    result.track = Track::from_v2(resource, included);
    const auto attributes = json::field(resource, "attributes");
    if (!attributes || !attributes->is_object()) {
        result.missing_resource = true;
        return result;
    }
    result.streamable = stream_permission(*attributes, "availability");
    if (const auto rules = relationship_first(resource, "usageRules", included)) {
        if (const auto policy = json::field(*rules, "attributes")) {
            const auto from = json::str(*policy, "validFrom");
            const auto since = from.empty() ? 0 : iso_timestamp_seconds(from);
            const auto now = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
            if (from.empty() || (since > 0 && since <= now)) {
                if (const auto permission = stream_permission(*policy, "subscription"))
                    result.streamable = permission;
            }
        }
    }
    const auto explicit_flag = json::field(*attributes, "explicit");
    const auto relationships = json::field(resource, "relationships");
    const auto artists = relationships ? json::field(*relationships, "artists") : std::nullopt;
    const auto ids = artists ? json::array(*artists, "data") : std::nullopt;
    result.can_match = valid_isrc(result.track.isrc) && !result.track.is_uploaded && explicit_flag && explicit_flag->is_bool()
        && !json::str(*attributes, "title").empty() && result.track.duration > 0 && ids && ids->size() > 0
        && ids->size() == result.track.artists.size()
        && std::ranges::all_of(result.track.artists, [](const TrackArtist &artist) { return artist.id > 0; });
    return result;
}

} // namespace

std::optional<RecordingPage> parse_recording_page(simdjson::dom::element root)
{
    const auto entries = json::array(root, "data");
    if (!entries)
        return std::nullopt;
    const auto included = build_included_map(root);
    RecordingPage page;
    page.next_cursor = next_page_cursor(root);
    for (auto entry : *entries) {
        const auto type = json::str(entry, "type");
        if (type == "videos") {
            CatalogueRecording video;
            video.track.is_video = true;
            page.entries.push_back(std::move(video));
            continue;
        }
        if (type != "tracks")
            return std::nullopt;
        const auto resource = resolve(included, type, json::str(entry, "id"));
        auto recording = read_recording(resource.value_or(entry), included);
        if (const auto meta = json::field(entry, "meta")) {
            if (const auto replacement = json::field(*meta, "replacement"))
                recording.relinked = json::str(*replacement, "status") == "REPLACED";
        }
        page.entries.push_back(std::move(recording));
    }
    return page;
}

std::optional<CatalogueRecording> parse_recording(simdjson::dom::element root)
{
    const auto data = json::field(root, "data");
    if (!data || json::str(*data, "type") != "tracks")
        return std::nullopt;
    return read_recording(*data, build_included_map(root));
}

bool is_replacement(const CatalogueRecording &original, const CatalogueRecording &candidate)
{
    const auto &a = original.track;
    const auto &b = candidate.track;
    return original.can_match && candidate.can_match && candidate.streamable == true
        && a.id > 0 && b.id > 0 && a.id != b.id && a.isrc == b.isrc && a.title == b.title
        && a.version == b.version && a.is_explicit == b.is_explicit && std::abs(a.duration - b.duration) <= 2
        && std::ranges::equal(a.artists, b.artists, {}, &TrackArtist::id, &TrackArtist::id);
}

} // namespace slidal::tidal
