#pragma once

#include "app-window.h"

#include "controllers/cover_loader.h"
#include "core/tidal/client.h"
#include "core/tidal/favorites.h"

#include <cstdint>
#include <memory>
#include <optional>
#include <string>

namespace slidal
{

class RadioController
{
  public:
    RadioController(tidal::TidalClient &client, tidal::FavoritesService &favorites,
                    CoverLoader &covers, slint::ComponentHandle<AppWindow> window);

    [[nodiscard]] static std::string track_radio_param(const Song &song);
    [[nodiscard]] static std::string artist_radio_param(const slint::SharedString &artist_id);
    void open(const std::string &param, const std::string &source_title, int album_id);
    void retry();
    void clear();
    void set_song_favorite(int track_id, bool favorite, bool is_video = false);
    void refresh_favorites(tidal::fav_kind kind);

    struct Seed {
        bool artist{false};
        bool mix{false};
        std::string id;
        int fallback_artist_id{0};
        std::string title;
        int album_id{};
    };

    [[nodiscard]] const std::optional<Seed> &source() const { return seed_; }

  private:
    void refresh_favorite();
    void start_load();
    void load_mix(const std::string &mix_id, std::uint64_t generation);
    void load_items_page(const std::string &mix_id, std::string cursor, std::uint64_t generation,
                         const std::shared_ptr<slint::VectorModel<Song>> &model,
                         const std::shared_ptr<int> &duration);
    void fail(const tidal::Error &error, std::uint64_t generation);

    tidal::TidalClient &client_;
    tidal::FavoritesService &favorites_;
    CoverLoader &covers_;
    slint::ComponentHandle<AppWindow> window_;
    std::optional<Seed> seed_;
    std::shared_ptr<slint::VectorModel<Song>> songs_;
    std::uint64_t generation_{0};
};

} // namespace slidal
