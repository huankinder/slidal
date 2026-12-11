#include "controllers/library_controller.h"

#include "core/tidal/routes.h"

namespace slidal
{

void LibraryController::queue_missing_snapshots()
{
    if (user_id_.empty() || window_->global<Library>().get_loading())
        return;
    missing_snapshots_.clear();
    for (const auto &playlist : collection_.playlists) {
        if ((!snapshot_load_ || playlist.id != snapshot_load_->id) && !snapshots_.contains(user_id_, playlist.id)) {
            missing_snapshots_.emplace_back(playlist.id, playlist.last_modified_at);
        }
    }
    if (!snapshot_timer_.running() && !snapshot_request_running_)
        schedule_snapshot_page();
}

void LibraryController::skip_snapshot(std::string_view playlist)
{
    std::erase_if(missing_snapshots_, [&](const auto &entry) { return entry.first == playlist; });
    if (snapshot_load_ && snapshot_load_->id == playlist)
        snapshot_load_.reset();
}

void LibraryController::schedule_snapshot_page(std::chrono::milliseconds delay)
{
    if (snapshot_load_ || !missing_snapshots_.empty())
        snapshot_timer_.start(slint::TimerMode::SingleShot, delay, [this] { fetch_snapshot_page(); });
}

void LibraryController::fetch_snapshot_page()
{
    if (snapshot_request_running_ || user_id_.empty())
        return;
    if (window_->global<Navigation>().get_page() == NavPage::Playlist
        && !window_->global<PlaylistView>().get_complete() && window_->global<PlaylistView>().get_error().empty()
        && !deferred_page_) {
        schedule_snapshot_page(std::chrono::seconds{1});
        return;
    }
    while (!snapshot_load_ && !missing_snapshots_.empty()) {
        auto [id, modified] = std::move(missing_snapshots_.front());
        missing_snapshots_.pop_front();
        if (snapshots_.contains(user_id_, id))
            continue;
        snapshot_load_ = std::make_shared<SnapshotLoad>();
        snapshot_load_->id = std::move(id);
        snapshot_load_->modified_at = modified;
    }
    if (!snapshot_load_)
        return;
    snapshot_request_running_ = true;
    const auto work = snapshot_load_;
    auto params = tidal::item_page_params("items,items.artists,items.albums,items.albums.coverArt,items.thumbnailArt",
                                          work->cursor, tidal::ItemIds::playable);
    client_.get_json<tidal::PlaylistItemsPage>(
        tidal::routes::playlist_items(work->id), std::move(params), tidal::parse_playlist_items,
        [this, work](tidal::PlaylistItemsPage page) {
            snapshot_request_running_ = false;
            if (work == snapshot_load_) {
                for (const auto &track : page.tracks)
                    work->songs.push_back(to_song(track));
                if (page.next_cursor.empty()) {
                    snapshots_.save(user_id_, work->id, work->modified_at, work->songs);
                    snapshot_load_.reset();
                } else if (work->seen_cursors.insert(page.next_cursor).second) {
                    work->cursor = std::move(page.next_cursor);
                } else {
                    snapshot_load_.reset();
                }
            }
            schedule_snapshot_page();
        },
        [this, work](tidal::Error error) {
            snapshot_request_running_ = false;
            if (error.status == 429 && error.retry_in.count() > 0) {
                schedule_snapshot_page(error.retry_in);
                return;
            }
            if (work == snapshot_load_)
                snapshot_load_.reset();
            schedule_snapshot_page();
        });
}
} // namespace slidal
