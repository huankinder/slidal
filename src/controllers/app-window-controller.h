#pragma once

#include "controllers/sidebar_controller.h"

#include "app-window.h"

#include "controllers/album_controller.h"
#include "controllers/artist_controller.h"
#include "controllers/cover_loader.h"
#include "controllers/activity_controller.h"
#include "controllers/feed_controller.h"
#include "controllers/library_controller.h"
#include "controllers/playlist_availability_controller.h"
#include "controllers/library_pages_controller.h"
#include "controllers/lyrics_controller.h"
#include "controllers/home_controller.h"
#include "controllers/explore_controller.h"
#include "controllers/player_controller.h"
#include "controllers/playlist_controller.h"
#include "controllers/radio_controller.h"
#include "controllers/credits_controller.h"
#include "controllers/now_playing_controller.h"
#include "controllers/artwork_controller.h"
#include "controllers/search_controller.h"
#include "controllers/settings_controller.h"
#include "core/recents_store.h"
#include "core/settings/settings_store.h"
#include "core/single_instance.h"
#include "core/text_collation.h"
#include "core/tidal/client.h"
#include "core/tidal/favorites.h"
#include "core/tidal/token_store.h"

#include <map>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace slidal
{

class AppWindowController
{
  public:
    AppWindowController(slint::ComponentHandle<AppWindow> window, std::vector<std::string> launch_args,
                        SettingsStore settings);
    ~AppWindowController();

    AppWindowController(const AppWindowController &) = delete;
    AppWindowController &operator=(const AppWindowController &) = delete;

    [[nodiscard]] bool is_primary() const { return instance_guard_.is_primary(); }

  private:
    struct NavEntry {
        enum Kind {
            Music,
            HomeShelf,
            Album,
            Artist,
            ArtistTopTracks,
            Radio,
            Feed,
            AlbumCredits,
            TrackCredits,
            Playlist,
            Search,
            LibraryCollection,
            Folder,
            Settings,
            Video,
        };
        Kind kind{Music};
        std::string str_param;
        MusicTab tab{MusicTab::Home};
        LibrarySection section{LibrarySection::Tracks};
        std::string title{};
        std::string module_id{};
        int linked_track_id{};
        int radio_album_id{};
    };

    void restore_session();
    void apply_window_chrome();
    void activate_window();
    void restore_window_geometry();
    void save_window_geometry();
    void open_music();
    void sign_in();
    void link_last_fm();
    void open_profile();
    void sign_out();
    void dismiss_search();
    bool open_share_link(std::string_view text);
    void play_card(MediaKind kind, const slint::SharedString &id, const slint::SharedString &title, bool shuffled);
    void open_home_shelf(const std::string &module_id, MusicTab tab);
    void index_shelf_item(MediaKind kind, Song song);
    std::size_t append_shelf_items(std::vector<tidal::DynamicItem> items);
    void load_home_shelf_page();
    void clear_home_shelf();
    void play_video_and_open(std::string id);
    void open_entry(const NavEntry &entry, bool push,
                    std::optional<NavTransition> forced_transition = std::nullopt);
    void go_back();
    void go_forward();
    void update_nav_flags();
    void forget_playlist(const slint::SharedString &id);
    void toggle_favorite(tidal::fav_kind kind, std::string id);
    void notify_favorite_error(const tidal::Error &error);

    single_instance::Guard instance_guard_;
    slint::ComponentHandle<AppWindow> window_;
    tidal::TokenStore tokens_;
    SettingsStore settings_store_;
    SidebarController sidebar_;
    RecentSearchStore recent_store_;
    tidal::TidalClient client_;
    tidal::FavoritesService favorites_;
    CoverLoader covers_;
    std::shared_ptr<const TextCollator> collator_;
    LibraryController library_;
    PlaylistAvailabilityController playlist_availability_;
    LibraryPagesController library_pages_;
    PlaylistController playlists_;
    AlbumController albums_;
    ArtistController artists_;
    SearchController search_;
    PlayerController player_;
    ActivityController activity_;
    RadioController radio_;
    CreditsController credits_;
    NowPlayingController now_playing_;
    ArtworkController artwork_;
    LyricsController lyrics_;
    HomeController home_;
    ExploreController explore_;
    FeedController<UploadsView> uploads_;
    struct ShelfPages {
        std::shared_ptr<slint::VectorModel<MediaCardRef>> cards;
        std::string next_cursor;
        tidal::HomeLink native_link;
        tidal::ExploreLink explore_link;
        std::size_t offset{};
        std::set<std::string> loaded_cursors;
        std::set<std::pair<MediaKind, std::string>> items;
        MusicTab tab{MusicTab::Home};
        MediaKind first_kind{MediaKind::None};
        bool mixed{};
        std::shared_ptr<slint::VectorModel<Song>> songs;
        std::shared_ptr<slint::VectorModel<int>> track_indices;
    } shelf_pages_;
    SettingsController settings_;
    std::vector<NavEntry> history_;
    int history_cursor_{-1};
    std::uint64_t share_link_generation_{};
};

} // namespace slidal
