#pragma once

#include "app-window.h"

#include "controllers/cover_loader.h"
#include "core/settings/settings_store.h"
#include "core/text_collation.h"
#include "core/tidal/client.h"
#include "core/tidal/favorites.h"
#include "core/tidal/models.h"

#include <cstddef>
#include <cstdint>
#include <deque>
#include <map>
#include <memory>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace slidal
{

class ArtistController
{
  public:
    ArtistController(tidal::TidalClient &client, tidal::FavoritesService &favorites,
                     CoverLoader &covers, slint::ComponentHandle<AppWindow> window,
                     SettingsStore &settings, std::shared_ptr<const TextCollator> collator);

    void open(std::string_view artist_id);
    void clear();
    void open_collection(std::string_view artist_id, std::string_view module_id);
    void set_track_favorite(int track_id, bool favorite);
    void set_following(const std::string &artist_id, bool following);
    void refresh_favorites(tidal::fav_kind kind);

  private:
    struct Shelf {
        std::string id;
        std::string title;
        std::vector<tidal::MediaCard> cards;
        std::vector<tidal::Track> tracks;
        std::set<std::string> seen;
        std::string cursor;
        std::set<std::string> cursors;
        std::size_t visible{14};
        bool failed{false};
        bool credits{false};
        bool preview_loaded{false};

        bool sortable() const;
        void append(std::vector<tidal::DynamicItem> items);
    };

    struct ArtistData {
        std::string id;
        tidal::ArtistDetail detail;
        std::vector<tidal::Track> top;
        std::string top_cursor;
        std::set<std::string> top_cursors;
        std::string page_id;
        std::string sections_cursor;
        std::set<std::string> sections_seen;
        std::vector<Shelf> shelves;
        std::map<std::string, std::set<std::string>> roles;
        std::size_t credited{0};
        float scroll{0};
        bool has_radio{false};
        bool sections_complete{false};
        bool top_loaded{false};
    };

    void apply_detail();
    void load_top_tracks();
    void publish_tracks();
    void load_discography();
    void load_sections();
    void publish_shelf(std::size_t index);
    void show_collection();
    void load_more();
    void schedule_page();
    void fetch_page(std::size_t index);
    void load_roles(const Shelf &shelf);
    void append_tracks(std::span<const tidal::Track> tracks);
    int order_for(const Shelf &shelf) const;
    void sort_releases(Shelf &shelf);
    std::shared_ptr<slint::VectorModel<MediaCardRef>>
    build_cards(const Shelf &shelf, std::size_t count);
    std::shared_ptr<slint::VectorModel<Song>>
    build_songs(std::span<const tidal::Track> tracks, bool guests = false);

    tidal::TidalClient &client_;
    tidal::FavoritesService &favorites_;
    CoverLoader &covers_;
    slint::ComponentHandle<AppWindow> window_;
    std::uint64_t generation_{0};
    SettingsStore &settings_;
    std::shared_ptr<const TextCollator> collator_;
    std::shared_ptr<ArtistData> current_;
    std::deque<std::shared_ptr<ArtistData>> cache_;
    std::shared_ptr<slint::VectorModel<DiscographyShelfRef>> rows_;
    slint::Timer page_timer_;
    bool fetching_{false};
    bool loading_tracks_{false};
    bool roles_failed_{false};
    std::size_t grid_limit_{28};
    std::size_t next_shelf_{0};
};

} // namespace slidal
