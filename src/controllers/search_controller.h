#pragma once

#include "app-window.h"

#include "controllers/cover_loader.h"
#include "core/recents_store.h"
#include "core/tidal/client.h"
#include "core/tidal/favorites.h"
#include "core/tidal/models.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace slidal
{

class SearchController
{
  public:
    SearchController(tidal::TidalClient &client, tidal::FavoritesService &favorites,
                     CoverLoader &covers, RecentSearchStore &recents,
                     slint::ComponentHandle<AppWindow> window);

    void request(std::string_view query);
    void open_results(std::string_view query);
    void clear();
    void show_recents();
    void remove_recent(std::string_view key);
    void clear_recents();
    void save_hit(MediaKind kind, std::string_view id);
    void remove_history(std::string_view id, std::string_view query);
    void set_track_favorite(int track_id, bool favorite);
    void refresh_favorites();
    [[nodiscard]] std::optional<tidal::Track> hit_track(std::string_view id) const;

  private:
    void apply(tidal::SearchSuggestions suggestions);
    void delete_entry(const std::string &id, const std::string &query);
    void after_delete(const std::string &id);
    std::shared_ptr<slint::VectorModel<SearchHistoryRef>>
    history_model(const std::vector<tidal::SearchHistoryEntry> &entries) const;
    void apply_main(tidal::SearchResults results, std::uint64_t generation);
    void apply_shelves(tidal::SearchResults results);
    void set_top_result(tidal::MediaCard card, std::uint64_t generation);
    std::shared_ptr<slint::VectorModel<MediaCardRef>>
    build_hits(std::vector<tidal::MediaCard> cards);

    tidal::TidalClient &client_;
    tidal::FavoritesService &favorites_;
    CoverLoader &covers_;
    RecentSearchStore &recents_store_;
    slint::ComponentHandle<AppWindow> window_;
    std::uint64_t suggestion_generation_{0};
    std::uint64_t results_generation_{0};
    std::vector<tidal::Track> hit_tracks_;
    std::vector<tidal::MediaCard> hit_cards_;
    std::uint64_t delete_generation_{0};
};

} // namespace slidal
