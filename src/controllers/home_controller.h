#pragma once

#include "controllers/feed_controller.h"
#include "controllers/personal_mixes_loader.h"
#include "core/settings/settings_store.h"
#include "core/tidal/home_feed.h"

#include <optional>
#include <set>

namespace slidal
{

HomeModuleRef build_feed_row(CoverLoader &covers, const tidal::HomeSection &section);

class HomeController
{
  public:
    HomeController(tidal::TidalClient &client, CoverLoader &covers, slint::ComponentHandle<AppWindow> window,
                   SettingsStore &settings);
    void identify(std::string_view user, std::string_view country);
    void open();
    void refresh();
    void clear(bool sign_out = false);
    const tidal::HomeSection *find(std::string_view id) const;
    tidal::Params params() const;

  private:
    struct Shelf {
        tidal::HomeSection data;
        std::optional<HomeModuleRef> row;
    };
    void load_more();
    void request_page(bool refresh);
    void changed();
    void fallback();
    void publish();

    tidal::TidalClient &client_;
    CoverLoader &covers_;
    slint::ComponentHandle<AppWindow> window_;
    SettingsStore &settings_;
    HomePreferences preferences_;
    std::vector<std::string> categories_;
    FeedController<HomeView> fallback_;
    PersonalMixesLoader mixes_;
    std::string user_;
    std::string country_;
    std::string refresh_id_;
    bool identified_{};
    bool opened_{};
    bool fallback_active_{};
    std::uint64_t generation_{};
    std::vector<Shelf> shelves_;
    std::string cursor_;
    std::set<std::string> seen_;
};

} // namespace slidal
