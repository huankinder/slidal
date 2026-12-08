#include "playlist_availability_controller.h"

#include "controllers/song_rows.h"
#include "core/tidal/routes.h"

#include <map>
#include <set>
#include <unordered_map>

namespace slidal
{
namespace
{
struct PlaylistEntry {
    int position;
    tidal::CatalogueRecording recording;
};

std::string title_of(const tidal::Track &track)
{
    if (track.title.empty() || track.title == "Unknown Track")
        return "#" + std::to_string(track.id);
    return track.version.empty() ? track.title : track.title + " (" + track.version + ")";
}
}

struct PlaylistAvailabilityController::Scan {
    std::string playlist_id;
    int position = 0;
    int unknown = 0;
    std::vector<PlaylistEntry> entries;
    size_t next_missing = 0;
    std::unordered_map<int, tidal::CatalogueRecording> checked_ids;
    std::map<std::string, std::vector<size_t>> searches;
    std::set<std::string> seen_cursors;
    std::shared_ptr<slint::VectorModel<UnavailableTrack>> rows = std::make_shared<slint::VectorModel<UnavailableTrack>>();
};

PlaylistAvailabilityController::PlaylistAvailabilityController(tidal::TidalClient &client,
                                                               slint::ComponentHandle<AppWindow> window)
    : client_(client), window_(std::move(window))
{
    auto &view = window_->global<PlaylistAvailability>();
    view.on_scan([this] { start(); });
    view.on_close([this] {
        current_.reset();
        window_->global<PlaylistAvailability>().set_visible(false);
    });
}

void PlaylistAvailabilityController::start()
{
    auto request = std::make_shared<Scan>();
    request->playlist_id = window_->global<PlaylistView>().get_playlist_id();
    if (request->playlist_id.empty())
        return;
    current_ = request;
    auto &view = window_->global<PlaylistAvailability>();
    view.set_rows(request->rows);
    view.set_unknown_count(0);
    view.set_incomplete(false);
    view.set_checking(true);
    view.set_visible(true);
    read_page(request, {});
}

bool PlaylistAvailabilityController::active(const Request &request) const
{
    return current_ == request && window_->global<PlaylistAvailability>().get_visible()
        && window_->global<Navigation>().get_page() == NavPage::Playlist
        && std::string_view(window_->global<PlaylistView>().get_playlist_id()) == request->playlist_id;
}

void PlaylistAvailabilityController::read_page(const Request &request, std::string cursor)
{
    tidal::Params params{{"include", "items,items.artists,items.albums,items.usageRules"}};
    if (!cursor.empty())
        params.emplace_back("page[cursor]", std::move(cursor));
    client_.get_json<tidal::RecordingPage>(
        tidal::routes::playlist_items(request->playlist_id), std::move(params), tidal::parse_recording_page,
        [this, request](tidal::RecordingPage page) {
            if (!active(request))
                return;
            for (auto &item : page.entries) {
                ++request->position;
                if (item.track.is_video || item.streamable == true)
                    continue;
                if (!item.streamable.has_value() && !item.missing_resource) {
                    ++request->unknown;
                    continue;
                }
                request->entries.push_back({request->position, std::move(item)});
            }
            if (!page.next_cursor.empty() && request->seen_cursors.insert(page.next_cursor).second) {
                read_page(request, std::move(page.next_cursor));
                return;
            }
            if (!page.next_cursor.empty())
                window_->global<PlaylistAvailability>().set_incomplete(true);
            request->seen_cursors.clear();
            check_missing(request);
        },
        [this, request](tidal::Error) {
            if (!active(request))
                return;
            window_->global<PlaylistAvailability>().set_incomplete(true);
            publish(request);
        });
}

void PlaylistAvailabilityController::check_missing(const Request &request)
{
    while (request->next_missing < request->entries.size()) {
        const auto index = request->next_missing++;
        auto &item = request->entries[index].recording;
        if (!item.missing_resource || item.track.id <= 0)
            continue;
        const int id = item.track.id;
        if (const auto cached = request->checked_ids.find(id); cached != request->checked_ids.end()) {
            item = cached->second;
            continue;
        }
        client_.get_json<tidal::CatalogueRecording>(
            tidal::routes::track(std::to_string(id)), {{"include", "artists,albums,usageRules"}}, tidal::parse_recording,
            [this, request, index, id](tidal::CatalogueRecording result) {
                if (!active(request))
                    return;
                if (result.track.id == id) {
                    request->checked_ids.emplace(id, result);
                    request->entries[index].recording = std::move(result);
                }
                check_missing(request);
            },
            [this, request, index, id](tidal::Error error) {
                if (!active(request))
                    return;
                if (error.status == 404 || error.status == 410) {
                    auto &missing = request->entries[index].recording;
                    missing.streamable = false;
                    request->checked_ids.emplace(id, missing);
                    check_missing(request);
                } else {
                    window_->global<PlaylistAvailability>().set_incomplete(true);
                    publish(request);
                }
            });
        return;
    }
    publish(request);
}

void PlaylistAvailabilityController::publish(const Request &request)
{
    std::set<int> missing_ids;
    for (const auto &entry : request->entries) {
        if (entry.recording.missing_resource && entry.recording.streamable == false)
            missing_ids.insert(entry.recording.track.id);
    }
    std::unordered_map<int, Track> displayed;
    const auto songs = window_->global<PlaylistView>().get_songs();
    if (songs && !missing_ids.empty()) {
        for (size_t i = 0; i < songs->row_count(); ++i) {
            if (auto song = songs->row_data(i); song && !song->track.is_video && missing_ids.erase(song->track.id))
                displayed.try_emplace(song->track.id, std::move(song->track));
            if (missing_ids.empty())
                break;
        }
    }
    std::vector<PlaylistEntry> unavailable;
    for (auto &entry : request->entries) {
        if (!entry.recording.streamable.has_value()) {
            ++request->unknown;
            continue;
        }
        if (*entry.recording.streamable)
            continue;
        const auto &track = entry.recording.track;
        UnavailableTrack row{};
        row.position = entry.position;
        row.title = title_of(track);
        std::string artists;
        for (const auto &artist : track.artists) {
            if (!artists.empty())
                artists += ", ";
            artists += artist.name;
        }
        row.artist = artists;
        row.album = track.album;
        if (const auto known = displayed.find(track.id); entry.recording.missing_resource && known != displayed.end()) {
            const auto &saved = known->second;
            if (!saved.title.empty() && saved.title != "Unknown Track") {
                row.title = saved.version.empty() ? saved.title : saved.title + " (" + saved.version + ")";
                row.album = saved.album;
                if (saved.artists && saved.artists->row_count() > 0)
                    row.artist = saved.artists->row_data(0).value().name;
            }
        }
        row.looking_up = entry.recording.can_match;
        if (row.looking_up)
            request->searches[track.isrc].push_back(unavailable.size());
        request->rows->push_back(row);
        unavailable.push_back(std::move(entry));
    }
    request->entries = std::move(unavailable);
    request->seen_cursors.clear();
    auto &view = window_->global<PlaylistAvailability>();
    view.set_unknown_count(request->unknown);
    view.set_checking(false);
    if (view.get_incomplete())
        stop_lookups(request);
    else
        find_matches(request);
}

void PlaylistAvailabilityController::find_matches(const Request &request, std::string cursor)
{
    if (request->searches.empty())
        return;
    tidal::Params params{{"filter[isrc]", request->searches.begin()->first}, {"include", "artists,albums,usageRules"}};
    if (!cursor.empty())
        params.emplace_back("page[cursor]", std::move(cursor));
    client_.get_json<tidal::RecordingPage>(
        tidal::routes::tracks(), std::move(params), tidal::parse_recording_page,
        [this, request](tidal::RecordingPage page) {
            if (!active(request))
                return;
            bool still_looking = false;
            auto &rows = request->rows;
            for (size_t index : request->searches.begin()->second) {
                auto row = rows->row_data(index).value();
                if (!row.looking_up)
                    continue;
                auto match = std::ranges::find_if(page.entries, [&](const auto &candidate) {
                    return tidal::is_replacement(request->entries[index].recording, candidate);
                });
                if (match != page.entries.end()) {
                    row.suggestion = to_song(match->track);
                    row.looking_up = false;
                    rows->set_row_data(index, row);
                } else if (page.next_cursor.empty()) {
                    row.looking_up = false;
                    rows->set_row_data(index, row);
                } else {
                    still_looking = true;
                }
            }
            if (still_looking) {
                if (request->seen_cursors.insert(page.next_cursor).second)
                    find_matches(request, std::move(page.next_cursor));
                else
                    stop_lookups(request);
                return;
            }
            request->searches.erase(request->searches.begin());
            request->seen_cursors.clear();
            find_matches(request);
        },
        [this, request](tidal::Error) {
            if (active(request))
                stop_lookups(request);
        });
}

void PlaylistAvailabilityController::stop_lookups(const Request &request)
{
    window_->global<PlaylistAvailability>().set_incomplete(true);
    for (size_t i = 0; i < request->rows->row_count(); ++i) {
        auto row = request->rows->row_data(i).value();
        if (row.looking_up) {
            row.looking_up = false;
            row.lookup_failed = true;
            request->rows->set_row_data(i, row);
        }
    }
}

} // namespace slidal
