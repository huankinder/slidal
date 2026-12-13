#include "playlist_availability_controller.h"

#include "controllers/song_rows.h"
#include "controllers/library_controller.h"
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
    std::string item;
    std::string stored_id;
    std::string previous_item;
    std::string previous_track;
    std::string added_at;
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
    std::string user;
    std::string previous_item;
    std::string previous_track;
    size_t next_search = 0;
    std::map<std::string, std::vector<tidal::Track>> text_results;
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
    std::map<size_t, std::map<int, Song>> verified_recordings;
    std::shared_ptr<slint::VectorModel<UnavailableTrack>> rows = std::make_shared<slint::VectorModel<UnavailableTrack>>();
};

PlaylistAvailabilityController::PlaylistAvailabilityController(tidal::TidalClient &client,
                                                               SettingsStore &settings, LibraryController &library,
                                                               slint::ComponentHandle<AppWindow> window)
    : client_(client), settings_(settings), library_(library), window_(std::move(window))
{
    auto &view = window_->global<PlaylistAvailability>();
    view.on_try_fix([this] { try_fix(); });
    view.on_replace([this](int index, int candidate) { replace(index, candidate); });
    view.on_scan([this] {
        if (!window_->global<PlaylistAvailability>().get_writing())
            start();
    });
    view.on_close([this] {
        current_.reset();
        window_->global<PlaylistAvailability>().set_visible(false);
    });
}

void PlaylistAvailabilityController::note_rate_limit(const tidal::Error &error)
{
    if (error.status == 429)
        retry_at_ = std::chrono::steady_clock::now() + std::max(std::chrono::seconds{2}, error.retry_in);
}

bool PlaylistAvailabilityController::cooling_down()
{
    const auto remaining = std::chrono::ceil<std::chrono::seconds>(retry_at_ - std::chrono::steady_clock::now());
    if (remaining.count() <= 0)
        return false;
    window_->global<PlaylistAvailability>().set_message(slint::SharedString{
        "TIDAL asked us to wait. Try again in " + std::to_string(remaining.count()) + " s."});
    return true;
}

void PlaylistAvailabilityController::start()
{
    auto request = std::make_shared<Scan>();
    request->user = window_->global<Library>().get_user_id();
    request->playlist_id = window_->global<PlaylistView>().get_playlist_id();
    if (request->playlist_id.empty())
        return;
    current_ = request;
    request->quality = settings_.get().streaming_quality;
    auto &view = window_->global<PlaylistAvailability>();
    view.set_writing(false);
    view.set_matching(false);
    view.set_message({});
    view.set_rows(request->rows);
    view.set_unknown_count(0);
    view.set_checked_count(0);
    view.set_check_count(0);
    view.set_incomplete(false);
    view.set_checking(true);
    view.set_visible(true);
    if (cooling_down()) {
        view.set_checking(false);
        view.set_incomplete(true);
        return;
    }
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
                auto previous_item = std::exchange(request->previous_item, item.track.item_id);
                auto previous_track = std::exchange(request->previous_track, item.track.stored_is_video ? "" : item.track.stored_media_id);
                if (item.needs_playback_check()) {
                    auto added_at = item.added_at;
                    auto membership = item.track.item_id;
                    auto stored = item.track.stored_is_video ? std::string{} : item.track.stored_media_id;
                    request->entries.push_back({request->position, std::move(item), std::move(membership), std::move(stored),
                                               std::move(previous_item), std::move(previous_track), std::move(added_at)});
                }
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
        [this, request](tidal::Error error) {
            note_rate_limit(error);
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
                note_rate_limit(error);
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
        request->readable.insert_or_assign(id, readable);
        resume();
    };
    client_.get_playback_info(id, quality,
        [this, request, checked](std::string body) {
            if (active(request))
                checked(tidal::parse_playback_info(body).has_value());
        },
        [this, request, checked, resume](tidal::Error error) {
            note_rate_limit(error);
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
        const auto &pending = settings_.get().pending_track_repairs;
        const auto prior = pending.find(entry.item);
        if (prior != pending.end() && prior->second.playlist == request->playlist_id && prior->second.user == request->user)
            row.pending_candidate = prior->second.candidate;
        row.position = entry.position;
        row.repairable = !entry.item.empty() && !entry.stored_id.empty() && !request->user.empty();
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
                auto &known_track = entry.recording.track;
                known_track.title = saved.title;
                known_track.version = saved.version;
                known_track.duration = saved.duration;
                if (saved.explicit_rating_known)
                    known_track.explicit_rating = saved.is_explicit;
                known_track.is_uploaded = saved.is_uploaded;
                known_track.artists.clear();
                std::string credits;
                for (size_t i = 0; saved.artists && i < saved.artists->row_count(); ++i) {
                    if (const auto artist = saved.artists->row_data(i)) {
                        known_track.artists.push_back({artist->id, std::string(artist->name)});
                        if (!credits.empty())
                            credits += ", ";
                        credits += std::string_view(artist->name);
                    }
                }
                row.artist = credits;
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
    else {
        view.set_matching(!request->searches.empty());
        find_matches(request);
    }
}

void PlaylistAvailabilityController::find_matches(const Request &request, std::string cursor)
{
    if (request->searches.empty()) {
        window_->global<PlaylistAvailability>().set_matching(false);
        return;
    }
    tidal::Params params{{"filter[isrc]", request->searches.begin()->first}, {"include", "artists,albums,usageRules"}};
    if (!cursor.empty())
        params.emplace_back("page[cursor]", std::move(cursor));
    client_.get_json<tidal::RecordingPage>(
        tidal::routes::tracks(), std::move(params), tidal::parse_recording_page,
        [this, request](tidal::RecordingPage page) {
            if (active(request))
                apply_matches(request, std::make_shared<tidal::RecordingPage>(std::move(page)));
        },
        [this, request](tidal::Error error) {
            note_rate_limit(error);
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
    for (size_t index : request->searches.begin()->second) {
        auto &matches = request->verified_recordings[index];
        for (const auto &candidate : page->entries) {
            if (!tidal::is_replacement(request->entries[index].recording, candidate))
                continue;
            const auto checked = request->readable.find(candidate.track.id);
            if (checked == request->readable.end()) {
                check_playback(request, candidate.track.id, request->quality,
                               [this, request, page] { apply_matches(request, page); });
                return;
            }
            if (checked->second)
                matches.try_emplace(candidate.track.id, to_song(candidate.track));
        }
    }
    if (!page->next_cursor.empty()) {
        if (request->seen_cursors.insert(page->next_cursor).second)
            find_matches(request, page->next_cursor);
        else
            stop_lookups(request);
        return;
    }
    for (size_t index : request->searches.begin()->second) {
        auto row = request->rows->row_data(index).value();
        auto &matches = request->verified_recordings[index];
        row.looking_up = false;
        if (matches.size() == 1) {
            row.suggestion = matches.begin()->second;
        } else if (matches.size() > 1) {
            std::vector<Song> choices;
            for (auto &[id, song] : matches)
                choices.push_back(std::move(song));
            row.candidates = std::make_shared<slint::VectorModel<Song>>(std::move(choices));
        }
        request->rows->set_row_data(index, row);
        request->verified_recordings.erase(index);
    }
    request->searches.erase(request->searches.begin());
    request->seen_cursors.clear();
    find_matches(request);
}

void PlaylistAvailabilityController::stop_lookups(const Request &request)
{
    window_->global<PlaylistAvailability>().set_matching(false);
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

void PlaylistAvailabilityController::try_fix()
{
    auto request = current_;
    auto &view = window_->global<PlaylistAvailability>();
    if (!request || !active(request) || view.get_checking() || view.get_matching() || view.get_writing() || view.get_incomplete())
        return;
    if (cooling_down())
        return;
    request->next_search = 0;
    view.set_matching(true);
    view.set_message({});
    search_next(request);
}

void PlaylistAvailabilityController::search_next(const Request &request)
{
    auto &view = window_->global<PlaylistAvailability>();
    while (active(request) && !view.get_incomplete() && request->next_search < request->entries.size()) {
        const size_t index = request->next_search;
        auto row = request->rows->row_data(index).value();
        if (row.searched || row.suggestion.track.id > 0 || (row.candidates && row.candidates->row_count() > 0)
            || row.repaired || row.artist.empty()) {
            ++request->next_search;
            continue;
        }
        const auto query = tidal::repair_search_query(row.artist, row.title);
        if (query.empty()) {
            ++request->next_search;
            continue;
        }
        if (const auto cached = request->text_results.find(query); cached != request->text_results.end()) {
            if (!show_candidates(request, index, cached->second))
                return;
            ++request->next_search;
            continue;
        }
        client_.get_json<tidal::SearchResults>(tidal::routes::search_results(),
            {{"filter[query]", query}, {"include", "tracks,tracks.artists,tracks.albums"}}, tidal::parse_search_results,
            [this, request, query](tidal::SearchResults result) {
                if (active(request)) {
                    request->text_results.emplace(query, std::move(result.tracks));
                    search_next(request);
                }
            },
            [this, request](tidal::Error error) {
                note_rate_limit(error);
                if (!active(request))
                    return;
                auto &state = window_->global<PlaylistAvailability>();
                state.set_matching(false);
                state.set_message(error.status == 429 ? "TIDAL asked us to slow down. Try again later."
                                                     : "Search stopped. Try fix again to continue.");
            });
        return;
    }
    view.set_matching(false);
}

bool PlaylistAvailabilityController::show_candidates(const Request &request, size_t index, const std::vector<tidal::Track> &tracks)
{
    const auto &original = request->entries[index].recording.track;
    std::vector<Song> choices;
    std::set<int> seen;
    std::vector<int> exact;
    for (const auto *candidate : tidal::ranked_repair_tracks(original, tracks)) {
        if (candidate->id <= 0 || candidate->id == original.id || !seen.insert(candidate->id).second)
            continue;
        choices.push_back(to_song(*candidate));
        if (tidal::same_named_recording(original, *candidate)) {
            const auto known = request->readable.find(candidate->id);
            if (known == request->readable.end() && !window_->global<PlaylistAvailability>().get_incomplete()) {
                check_playback(request, candidate->id, request->quality, [this, request] { search_next(request); });
                return false;
            }
            if (known != request->readable.end() && known->second)
                exact.push_back(candidate->id);
        }
    }
    auto row = request->rows->row_data(index).value();
    if (exact.size() == 1) {
        const auto verified = std::ranges::find_if(choices, [&](const Song &song) { return song.track.id == exact.front(); });
        row.suggestion = *verified;
    }
    row.candidates = std::make_shared<slint::VectorModel<Song>>(std::move(choices));
    row.searched = true;
    request->rows->set_row_data(index, row);
    return true;
}

void PlaylistAvailabilityController::replace(int index, int candidate)
{
    auto request = current_;
    auto &state = window_->global<PlaylistAvailability>();
    if (!request || !active(request) || index < 0 || size_t(index) >= request->entries.size() || candidate <= 0
        || state.get_matching() || state.get_writing() || !window_->global<PlaylistView>().get_can_edit()
        || request->user.empty() || request->user != std::string_view(window_->global<Library>().get_user_id()))
        return;
    const auto row = request->rows->row_data(index).value();
    if (!row.repairable || row.repaired)
        return;
    bool offered = row.suggestion.track.id == candidate || row.pending_candidate == candidate;
    for (size_t i = 0; !offered && row.candidates && i < row.candidates->row_count(); ++i)
        offered = row.candidates->row_data(i)->track.id == candidate;
    if (!offered || state.get_incomplete() || cooling_down())
        return;
    state.set_writing(true);
    state.set_message("Verifying replacement…");
    check_playback(request, candidate, request->quality, [this, request, index, candidate] {
        const auto result = request->readable.find(candidate);
        if (window_->global<PlaylistAvailability>().get_incomplete() || result == request->readable.end() || !result->second) {
            write_status(request, "Could not verify playback for this recording.");
            return;
        }
        write_repair(request, index, candidate);
    });
}

void PlaylistAvailabilityController::write_status(const Request &request, std::string_view message)
{
    if (active(request)) {
        auto &state = window_->global<PlaylistAvailability>();
        state.set_writing(false);
        state.set_message(slint::SharedString{message});
    }
}

void PlaylistAvailabilityController::write_repair(const Request &request, size_t index, int candidate)
{
    const auto &entry = request->entries[index];
    const auto &pending = settings_.get().pending_track_repairs;
    const auto found = pending.find(entry.item);
    PendingTrackRepair repair;
    if (found != pending.end()) {
        repair = found->second;
        if (repair.candidate != candidate || repair.user != request->user || repair.playlist != request->playlist_id) {
            write_status(request, "Finish the earlier replacement for this occurrence first.");
            return;
        }
        if (!repair.inserted_item.empty() || entry.previous_item != repair.previous_item) {
            if (!repair.inserted_item.empty() && entry.previous_item == repair.inserted_item
                && entry.previous_track == std::to_string(candidate))
                remove_original(request, index);
            else
                write_status(request, "The playlist changed during repair. Check the two entries before continuing.");
            return;
        }
    } else {
        repair = {request->user, request->playlist_id, entry.previous_item, tidal::generate_uuid(), candidate, {}};
    }
    if (repair.request_id.empty() || !settings_.set_pending_repair(entry.item, repair)) {
        write_status(request, "Could not save the repair. Try again after checking local storage.");
        return;
    }
    const auto body = tidal::insert_replacement_body(candidate, entry.item, entry.added_at);
    client_.mutate_json<tidal::RepairInsertion>(tidal::http_method::post, tidal::routes::playlist_items(request->playlist_id),
        {}, body, [candidate](simdjson::dom::element json) { return tidal::repair_insertion_receipt(json, candidate); },
        [this, request, index, repair](tidal::RepairInsertion added) mutable {
            if (added.skipped) {
                settings_.finish_repair(request->entries[index].item);
                write_status(request, "TIDAL skipped this recording. The original is still in place.");
                return;
            }
            if (added.item == request->entries[index].item) {
                write_status(request, "TIDAL returned the original occurrence. Check the playlist before retrying.");
                return;
            }
            repair.inserted_item = std::move(added.item);
            if (!settings_.set_pending_repair(request->entries[index].item, repair)) {
                if (active(request))
                    window_->global<PlaylistAvailability>().set_incomplete(true);
                write_status(request, "Recording inserted. Could not save its receipt. Check local storage before resuming.");
                return;
            }
            if (active(request) && window_->global<PlaylistView>().get_can_edit())
                remove_original(request, index);
            else {
                library_.reload_items(request->playlist_id);
                write_status(request, "Recording inserted. Reopen the playlist to resume.");
            }
        },
        [this, request, index](tidal::Error error) {
            note_rate_limit(error);
            if (error.status >= 400 && error.status < 500 && error.status != 409)
                settings_.finish_repair(request->entries[index].item);
            if (active(request))
                window_->global<PlaylistAvailability>().set_incomplete(true);
            write_status(request, "Could not confirm the insert. Rescan before retrying.");
        }, repair.request_id);
}

void PlaylistAvailabilityController::remove_original(const Request &request, size_t index)
{
    const auto &entry = request->entries[index];
    const auto body = tidal::remove_occurrence_body(entry.stored_id, entry.item);
    client_.mutate_json<bool>(tidal::http_method::del, tidal::routes::playlist_items(request->playlist_id), {}, body,
        [](simdjson::dom::element) -> std::optional<bool> { return true; },
        [this, request, index](bool) {
            settings_.finish_repair(request->entries[index].item);
            library_.reload_items(request->playlist_id);
            if (active(request)) {
                auto row = request->rows->row_data(index).value();
                row.repaired = true;
                request->rows->set_row_data(index, row);
                write_status(request, "Replaced.");
            }
        },
        [this, request](tidal::Error error) {
            note_rate_limit(error);
            library_.reload_items(request->playlist_id);
            if (active(request))
                window_->global<PlaylistAvailability>().set_incomplete(true);
            write_status(request, "Recording inserted. Rescan to finish removing the original.");
        });
}

} // namespace slidal
