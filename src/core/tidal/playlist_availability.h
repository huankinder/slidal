#pragma once

#include "models.h"

namespace slidal::tidal
{

struct CatalogueRecording {
    Track track;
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
bool is_replacement(const CatalogueRecording &original, const CatalogueRecording &candidate);

} // namespace slidal::tidal
