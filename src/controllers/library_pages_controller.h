#pragma once

#include "app-window.h"

#include "controllers/cover_loader.h"
#include "controllers/song_rows.h"
#include "core/text_collation.h"
#include "core/tidal/client.h"
#include "core/tidal/favorites.h"
#include "core/tidal/models.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace slidal
{

class LibraryController;

class LibraryPagesController
{
  public:
    enum class ViewKind : std::size_t { albums,
                                        profiles,
                                        playlists,
                                        mixes,
                                        folder,
                                        videos };

    LibraryPagesController(tidal::TidalClient &client, tidal::FavoritesService &favorites,
                           LibraryController &library, CoverLoader &covers, std::shared_ptr<const TextCollator> collator,
                           slint::ComponentHandle<AppWindow> window);

    void open(LibrarySection section);
    void open_folder(std::string_view id);
    void refresh_current();
    void refresh_folder();
    void clear();
    void collection_page(const tidal::LibrarySnapshot &page, bool reset);
    void refresh_favorite_collection(tidal::fav_kind kind);
    void commit_track_favorite(int track_id, bool favorite);
    void set_filter(ViewKind kind, std::string text);
    void set_sort(ViewKind kind, CollectionSort field);
    void set_track_favorite(int track_id, bool favorite);
    void sort_tracks(SongSort column, bool ascending);

  private:
    struct CardView {
        std::vector<tidal::MediaCard> all;
        std::optional<std::vector<tidal::MediaCard>> replacement;
        std::unordered_map<std::string, std::size_t> index_by_id;
        std::vector<std::size_t> order;
        std::string filter;
        CollectionSort sort_field{CollectionSort::DateAdded};
        bool sort_ascending{false};
        std::map<CollectionSort, bool> sort_ascending_by_field;
        bool order_dirty{true};
        std::uint64_t generation{0};
        std::shared_ptr<slint::VectorModel<MediaCardRef>> cards;
    };

    void open_tracks();
    void fetch_tracks_page(std::uint64_t generation, std::string cursor);
    void attach_song_covers(std::size_t first_row);
    void open_card_view(ViewKind kind, NavPage page);
    void fetch_cards_page(ViewKind kind, std::string cursor);
    void open_collection(ViewKind kind, NavPage page);
    void fetch_folder_page(std::uint64_t generation, std::string cursor);
    void append_snapshot(ViewKind kind, const tidal::LibrarySnapshot &page);
    std::string folder_title(const std::string &id) const;
    void publish_cards(ViewKind kind);
    void finish_cards(ViewKind kind, slint::SharedString error = {});
    void publish_sort_state(ViewKind kind);
    void rebuild_order(ViewKind kind);
    void schedule_cover_patches(ViewKind kind, std::size_t first_card);
    void reset_cards(ViewKind kind, bool retain_current = false);

    [[nodiscard]] CardView &view_for(ViewKind kind)
    {
        return views_[static_cast<std::size_t>(kind)];
    }

    tidal::TidalClient &client_;
    tidal::FavoritesService &favorites_;
    LibraryController &library_;
    CoverLoader &covers_;
    std::shared_ptr<const TextCollator> collator_;
    slint::ComponentHandle<AppWindow> window_;
    std::array<CardView, 6> views_;
    std::string folder_id_;
    std::uint64_t tracks_generation_{0};
    std::unordered_set<int> tracks_removed_;
    bool tracks_paging_{false};
    int tracks_next_order_{0};
    std::shared_ptr<SongSortState> tracks_sort_;
    std::shared_ptr<slint::VectorModel<Song>> tracks_model_;
    std::optional<std::vector<Song>> replacement_tracks_;
    std::shared_ptr<slint::SortModel<Song>> tracks_sorted_;
};

} // namespace slidal
