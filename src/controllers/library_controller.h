#pragma once

#include "app-window.h"

#include "controllers/cover_loader.h"
#include "controllers/playlist_rows.h"
#include "controllers/playlist_snapshot.h"
#include "controllers/song_rows.h"
#include "core/text_collation.h"
#include "core/settings/settings_store.h"
#include "core/tidal/client.h"
#include "core/tidal/favorites.h"
#include "core/tidal/models.h"

#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace slidal
{

class LibraryController
{
  public:
    LibraryController(tidal::TidalClient &client, tidal::FavoritesService &favorites,
                      CoverLoader &covers, std::shared_ptr<const TextCollator> collator,
                      slint::ComponentHandle<AppWindow> window, SettingsStore &settings);

    void refresh();
    void ensure_picker_playlists();
    [[nodiscard]] const tidal::LibrarySnapshot &collection() const { return collection_; }
    void set_on_collection_page(std::function<void(const tidal::LibrarySnapshot &, bool)> listener);
    void set_on_user_identified(std::function<void(std::string_view, std::string_view)> listener);
    void clear();
    void select(std::string_view playlist_id);
    slint::Image playlist_cover(const std::string &playlist_id) const;
    void update_playlist(const tidal::Playlist &playlist);
    void remove_song(const std::string &playlist_id, const std::string &item_id);
    void reload_items(const std::string &playlist_id);
    void forget_playlist(std::string_view playlist_id);
    void with_songs(MediaKind kind, const std::string &id,
                    std::function<void(std::shared_ptr<slint::Model<Song>>)> on_ready);
    void set_track_favorite(int track_id, bool favorite);
    void set_video_favorite(int track_id, bool favorite);
    void set_playlist_favorite(const std::string &playlist_id, bool favorite);
    void refresh_favorites(tidal::fav_kind kind);
    void sort_tracks(SongSort column, bool ascending);

  private:
    void restore_sort(const std::string &playlist);
    void append_collection(const tidal::LibrarySnapshot &page);
    void append_playlist(const std::shared_ptr<slint::VectorModel<PlaylistRef>> &rows, const tidal::Playlist &playlist);
    void reset_picker_playlists();
    void fetch_picker_page(std::uint64_t generation, std::string cursor);
    void cache_items(const std::string &playlist_id, std::vector<Song> songs,
                     std::optional<std::int64_t> modified_at = std::nullopt);
    void apply_playlist(const tidal::Playlist &playlist, std::uint64_t generation);
    void fetch_playlist_detail(std::string playlist_id, std::uint64_t generation, bool has_cached);
    void fetch_user_id();
    void request_account_details();
    void queue_missing_snapshots();
    void schedule_snapshot_page(std::chrono::milliseconds delay = std::chrono::milliseconds{500});
    void fetch_snapshot_page();
    void skip_snapshot(std::string_view playlist);
    void load_items(std::string playlist_id, std::uint64_t generation, bool refresh_visible = false);
    void publish_playlist_songs();
    void fetch_library_page(std::uint64_t generation, std::string cursor);
    void fetch_page(std::string playlist_id, std::uint64_t generation, std::string cursor,
                    std::shared_ptr<PlaylistRows> model, bool can_retry = true);
    void load_next_queued_album();
    void fetch_card_songs(MediaKind kind, const std::string &id, std::function<bool()> is_current,
                          std::string cursor, std::shared_ptr<std::vector<Song>> accumulated,
                          std::function<void(std::shared_ptr<slint::Model<Song>>)> on_ready);
    void load_visible_covers();

    tidal::TidalClient &client_;
    tidal::FavoritesService &favorites_;
    CoverLoader &covers_;
    std::shared_ptr<const TextCollator> collator_;
    slint::ComponentHandle<AppWindow> window_;
    struct CachedItems {
        std::vector<Song> songs;
        std::optional<std::int64_t> modified_at;
        std::uint64_t last_used;
    };

    tidal::LibrarySnapshot collection_;
    std::shared_ptr<slint::VectorModel<PlaylistRef>> playlist_refs_;
    std::shared_ptr<slint::VectorModel<FolderRef>> folder_refs_;
    std::shared_ptr<slint::VectorModel<PlaylistRef>> extra_playlists_;
    std::unordered_set<std::string> picker_ids_;
    std::function<void(const tidal::LibrarySnapshot &, bool)> on_collection_page_;
    std::function<void(std::string_view, std::string_view)> on_user_identified_;
    std::unordered_map<std::string, CachedItems> items_cache_;
    PlaylistSnapshotStore snapshots_;
    struct SnapshotLoad {
        std::string id;
        std::int64_t modified_at{};
        std::string cursor;
        std::vector<Song> songs;
        std::unordered_set<std::string> seen_cursors;
    };
    std::deque<std::pair<std::string, std::int64_t>> missing_snapshots_;
    std::shared_ptr<SnapshotLoad> snapshot_load_;
    bool snapshot_request_running_{false};
    slint::Timer snapshot_timer_;
    bool validating_snapshot_{false};
    bool identifying_user_{false};
    bool account_details_requested_{false};
    std::function<void()> pending_playlist_open_;
    std::optional<std::int64_t> current_items_modified_at_;
    std::uint64_t cache_clock_{0};
    std::unordered_set<std::string> current_collaborator_ids_;
    SettingsStore &settings_;
    std::map<std::string, PlaylistSortPreference> pending_sorts_;
    std::string user_id_;
    std::string current_owner_id_;
    std::uint64_t request_generation_{0};
    std::uint64_t card_songs_generation_{0};
    std::uint64_t album_queue_generation_{0};
    std::deque<std::string> pending_album_ids_;
    std::uint64_t library_generation_{0};
    std::shared_ptr<SongSortState> playlist_sort_;
    std::shared_ptr<PlaylistRows> playlist_songs_;
    std::function<void()> deferred_page_;
    slint::Timer playlist_retry_;
    std::unordered_map<size_t, std::string> visible_cover_requests_;
    slint::Timer cover_timer_;
    std::shared_ptr<slint::SortModel<Song>> playlist_sorted_;
};

} // namespace slidal
