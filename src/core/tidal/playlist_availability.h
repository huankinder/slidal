#pragma once

#include "models.h"

namespace slidal::tidal
{

struct CatalogueRecording {
    Track track;
    std::string added_at;
    std::optional<bool> streamable;
    bool missing_resource = false;
    bool relinked = false;
    bool can_match = false;

    [[nodiscard]] bool needs_playback_check() const { return !track.is_video && (relinked || streamable != true); }
};

struct RecordingPage {
    std::vector<CatalogueRecording> entries;
    std::string next_cursor;
};

std::optional<RecordingPage> parse_recording_page(simdjson::dom::element root);
std::optional<CatalogueRecording> parse_recording(simdjson::dom::element root);
struct RepairInsertion {
    std::string item;
    bool skipped = false;
};

std::optional<RepairInsertion> repair_insertion_receipt(simdjson::dom::element root, int candidate);
std::string insert_replacement_body(int candidate, std::string_view item, std::string_view added_at);
std::string remove_occurrence_body(std::string_view stored_media, std::string_view item);
std::string repair_search_query(std::string_view artist, std::string_view title);
std::vector<const Track *> ranked_repair_tracks(const Track &original, const std::vector<Track> &results);
bool same_named_recording(const Track &original, const Track &candidate);
bool is_replacement(const CatalogueRecording &original, const CatalogueRecording &candidate);

} // namespace slidal::tidal
