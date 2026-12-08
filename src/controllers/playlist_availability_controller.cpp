#include "playlist_availability_controller.h"

#include "controllers/song_rows.h"
#include "core/settings/settings_store.h"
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
    size_t next_playback = 0;
    tidal::StreamingQuality quality{};
    std::unordered_map<int, tidal::CatalogueRecording> checked_ids;
    std::unordered_map<int, bool> readable;
    std::map<std::string, std::vector<size_t>> searches;
    std::set<std::string> seen_cursors;
    std::shared_ptr<slint::VectorModel<UnavailableTrack>> rows = std::make_shared<slint::VectorModel<UnavailableTrack>>();
};

PlaylistAvailabilityController::PlaylistAvailabilityController(tidal::TidalClient &client,
                                                               const SettingsStore &settings,
                                                               slint::ComponentHandle<AppWindow> window)
    : client_(client), settings_(settings), window_(std::move(window))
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
    request->quality = settings_.get().streaming_quality;
    auto &view = window_->global<PlaylistAvailability>();
    view.set_rows(request->rows);
    view.set_unknown_count(0);
    view.set_checked_count(0);
    view.set_check_count(0);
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
    auto params = tidal::item_page_params("items,items.artists,items.albums,items.usageRules",
                                          std::move(cursor), tidal::ItemIds::playable);
    client_.get_json<tidal::RecordingPage>(
        tidal::routes::playlist_items(request->playlist_id), std::move(params), tidal::parse_recording_page,
        [this, request](tidal::RecordingPage page) {
            if (!active(request))
                return;
            for (auto &item : page.entries) {
                ++request->position;
                if (!item.needs_playback_check())
                    continue;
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
                if (error.status == 403 || error.status == 404 || error.status == 410) {
                    auto &missing = request->entries[index].recording;
                    request->checked_ids.emplace(id, missing);
                    check_missing(request);
                } else {
                    window_->global<PlaylistAvailability>().set_incomplete(true);
                    publish(request);
                }
            });
        return;
    }
    window_->global<PlaylistAvailability>().set_check_count(static_cast<int>(request->entries.size()));
    verify_entries(request);
}

void PlaylistAvailabilityController::verify_entries(const Request &request)
{
    auto &view = window_->global<PlaylistAvailability>();
    while (!view.get_incomplete() && request->next_playback < request->entries.size()) {
        view.set_checked_count(static_cast<int>(request->next_playback));
        const int id = request->entries[request->next_playback++].recording.track.id;
        if (id <= 0 || request->readable.contains(id))
            continue;
        check_playback(request, id, request->quality, [this, request] { verify_entries(request); });
        return;
    }
    view.set_checked_count(static_cast<int>(request->next_playback));
    publish(request);
}

void PlaylistAvailabilityController::check_playback(const Request &request, int id, tidal::StreamingQuality quality,
                                                   std::function<void()> resume)
{
    auto checked = [this, request, id, quality, resume](bool readable) {
        if (!active(request))
            return;
        if (!readable) {
            if (auto lower = tidal::next_quality(quality)) {
                check_playback(request, id, *lower, resume);
                return;
            }
        }
        request->readable.emplace(id, readable);
        resume();
    };
    client_.get_playback_info(id, quality,
        [this, request, checked](std::string body) {
            if (active(request))
                checked(tidal::parse_playback_info(body).has_value());
        },
        [this, request, checked, resume](tidal::Error error) {
            if (!active(request))
                return;
            if (error.status == 403 || error.status == 404 || error.status == 410) {
                checked(false);
                return;
            }
            window_->global<PlaylistAvailability>().set_incomplete(true);
            resume();
        });
}

void PlaylistAvailabilityController::publish(const Request &request)
{
    std::set<int> missing_ids;
    for (const auto &entry : request->entries) {
        const auto verified = request->readable.find(entry.recording.track.id);
        if (entry.recording.missing_resource && verified != request->readable.end() && !verified->second)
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
        const auto verified = request->readable.find(entry.recording.track.id);
        if (verified == request->readable.end()) {
            ++request->unknown;
            continue;
        }
        if (verified->second)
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
            if (active(request))
                apply_matches(request, std::make_shared<tidal::RecordingPage>(std::move(page)));
        },
        [this, request](tidal::Error) {
            if (active(request))
                stop_lookups(request);
        });
}

void PlaylistAvailabilityController::apply_matches(const Request &request, const std::shared_ptr<tidal::RecordingPage> &page)
{
    if (window_->global<PlaylistAvailability>().get_incomplete()) {
        stop_lookups(request);
        return;
    }
    bool need_next_page = false;
    for (size_t index : request->searches.begin()->second) {
        auto row = request->rows->row_data(index).value();
        if (!row.looking_up)
            continue;
        for (const auto &candidate : page->entries) {
            if (!tidal::is_replacement(request->entries[index].recording, candidate))
                continue;
            const auto checked = request->readable.find(candidate.track.id);
            if (checked == request->readable.end()) {
                check_playback(request, candidate.track.id, request->quality,
                               [this, request, page] { apply_matches(request, page); });
                return;
            }
            if (checked->second) {
                row.suggestion = to_song(candidate.track);
                break;
            }
        }
        row.looking_up = row.suggestion.track.id == 0 && !page->next_cursor.empty();
        need_next_page |= row.looking_up;
        request->rows->set_row_data(index, row);
    }
    if (need_next_page) {
        if (request->seen_cursors.insert(page->next_cursor).second)
            find_matches(request, page->next_cursor);
        else
            stop_lookups(request);
        return;
    }
    request->searches.erase(request->searches.begin());
    request->seen_cursors.clear();
    find_matches(request);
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
