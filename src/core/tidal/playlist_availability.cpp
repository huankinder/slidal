#include "playlist_availability.h"

#include <algorithm>
#include <chrono>
#include <cmath>

namespace slidal::tidal
{
namespace
{

enum class Annotations { all, edition_only };

bool equal_ignoring_ascii_case(std::string_view left, std::string_view right)
{
    const auto lower = [](char c) { return c >= 'A' && c <= 'Z' ? char(c - 'A' + 'a') : c; };
    return std::ranges::equal(left, right, {}, lower, lower);
}

bool edition_label(std::string_view text)
{
    const auto first = text.find_first_not_of(" \t\r\n");
    if (first == text.npos)
        return false;
    text = text.substr(first, text.find_last_not_of(" \t\r\n") - first + 1);
    return equal_ignoring_ascii_case(text, "Deluxe Edition");
}

std::string without_annotations(std::string_view text, Annotations remove)
{
    // Record balanced pairs so a stray opener in a real title cannot swallow the rest of it.
    std::vector<size_t> end(text.size(), text.npos);
    std::vector<size_t> opens;
    for (size_t i = 0; i < text.size(); ++i) {
        const char c = text[i];
        if (c == '(' || c == '[') {
            opens.push_back(i);
        } else if (c == ')' || c == ']') {
            if (opens.empty() || text[opens.back()] != (c == ')' ? '(' : '[')) {
                opens.clear();
                continue;
            }
            end[opens.back()] = i;
            opens.pop_back();
        }
    }

    std::string result;
    bool space = false;
    for (size_t i = 0; i < text.size(); ++i) {
        if (end[i] != text.npos && (remove == Annotations::all || edition_label(text.substr(i + 1, end[i] - i - 1)))) {
            i = end[i];
            space = true;
        } else if (text[i] == ' ' || text[i] == '\t' || text[i] == '\n' || text[i] == '\r') {
            space = true;
        } else {
            if (space && !result.empty())
                result += ' ';
            result += text[i];
            space = false;
        }
    }
    return result;
}

bool same_title_and_version(const Track &original, const Track &candidate)
{
    const auto title = without_annotations(original.title, Annotations::edition_only);
    const auto version = [](std::string_view value) {
        return edition_label(value) ? std::string{} : without_annotations(value, Annotations::edition_only);
    };
    return !title.empty() && title == without_annotations(candidate.title, Annotations::edition_only)
        && version(original.version) == version(candidate.version);
}

bool same_credit(const Track &original, const Track &candidate)
{
    return !original.artists.empty() && std::ranges::equal(original.artists, candidate.artists, [](const auto &a, const auto &b) {
        return !a.name.empty() && a.name == b.name && (a.id <= 0 || b.id <= 0 || a.id == b.id);
    });
}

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
            if (const auto meta = json::field(entry, "meta")) {
                video.track.item_id = json::str(*meta, "itemId");
                read_stored_media(video.track, entry, *meta);
            }
            page.entries.push_back(std::move(video));
            continue;
        }
        if (type != "tracks")
            return std::nullopt;
        const auto resource = resolve(included, type, json::str(entry, "id"));
        auto recording = read_recording(resource.value_or(entry), included);
        if (const auto meta = json::field(entry, "meta")) {
            recording.track.item_id = json::str(*meta, "itemId");
            recording.added_at = json::str(*meta, "addedAt");
            read_stored_media(recording.track, entry, *meta);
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

std::optional<RepairInsertion> repair_insertion_receipt(simdjson::dom::element root, int candidate)
{
    const auto added = parse_playlist_items_add(root);
    if (!added)
        return std::nullopt;
    if (added->already_present || added->not_found)
        return RepairInsertion{{}, true};
    const auto data = json::array(root, "data");
    if (!data || data->size() != 1)
        return std::nullopt;
    const auto entry = json::first(*data).value();
    const auto meta = json::field(entry, "meta");
    if (json::str(entry, "type") != "tracks" || json::str(entry, "id") != std::to_string(candidate) || !meta)
        return std::nullopt;
    const auto item = json::str(*meta, "itemId");
    if (item.empty())
        return std::nullopt;
    return RepairInsertion{item, false};
}

std::string insert_replacement_body(int candidate, std::string_view item, std::string_view added_at)
{
    return json::emit([&](json::Writer &writer) {
        writer.obj("meta", [&](auto &meta) {
            meta.kv("onDuplicates", "ADD");
            meta.kv("positionBefore", item);
        });
        writer.arr("data", [&](auto &rows) {
            rows.obj_item([&](auto &row) {
                row.kv("type", "tracks");
                row.kv("id", std::to_string(candidate));
                if (!added_at.empty())
                    row.obj("meta", [&](auto &meta) { meta.kv("addedAt", added_at); });
            });
        });
    });
}

std::string remove_occurrence_body(std::string_view stored_media, std::string_view item)
{
    return json::emit([&](json::Writer &writer) {
        writer.arr("data", [&](auto &rows) {
            rows.obj_item([&](auto &row) {
                row.kv("type", "tracks");
                row.kv("id", stored_media);
                row.obj("meta", [&](auto &meta) { meta.kv("itemId", item); });
            });
        });
    });
}

std::string repair_search_query(std::string_view artist, std::string_view title)
{
    const auto credit = without_annotations(artist, Annotations::all);
    const auto song = without_annotations(title, Annotations::all);
    if (credit.empty() || song.empty())
        return {};
    return credit + " " + song;
}

std::vector<const Track *> ranked_repair_tracks(const Track &original, const std::vector<Track> &results)
{
    std::vector<const Track *> ordered;
    ordered.reserve(results.size());
    for (const auto &track : results)
        ordered.push_back(&track);
    const auto wanted = without_annotations(original.title, Annotations::all);
    const auto titles_end = std::stable_partition(ordered.begin(), ordered.end(), [&](const Track *track) {
        return equal_ignoring_ascii_case(wanted, without_annotations(track->title, Annotations::all));
    });
    const auto credits_end = std::stable_partition(ordered.begin(), titles_end, [&](const Track *track) {
        // Reissues can use another artist page. A name match helps discovery; verification also checks IDs.
        return !original.artists.empty() && std::ranges::equal(original.artists, track->artists, [](const auto &a, const auto &b) {
            return !a.name.empty() && equal_ignoring_ascii_case(a.name, b.name);
        });
    });
    std::stable_partition(ordered.begin(), credits_end, [&](const Track *track) {
        return same_title_and_version(original, *track);
    });
    return ordered;
}

bool same_named_recording(const Track &original, const Track &candidate)
{
    if (original.id == candidate.id || original.title.empty() || original.title == "Unknown Track"
        || original.is_explicit != candidate.is_explicit || original.is_uploaded || candidate.is_uploaded
        || original.duration <= 0 || candidate.duration <= 0 || std::abs(original.duration - candidate.duration) > 2)
        return false;
    return same_credit(original, candidate) && same_title_and_version(original, candidate);
}

bool is_replacement(const CatalogueRecording &original, const CatalogueRecording &candidate)
{
    const auto &a = original.track;
    const auto &b = candidate.track;
    return original.can_match && candidate.can_match && candidate.streamable == true
        && a.id > 0 && b.id > 0 && a.isrc == b.isrc && same_named_recording(a, b);
}

} // namespace slidal::tidal
