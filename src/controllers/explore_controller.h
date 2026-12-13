#pragma once

#include "controllers/feed_controller.h"
#include "core/settings/settings_store.h"
#include "core/tidal/explore.h"

#include <set>

namespace slidal
{

class ExploreController
{
  public:
    ExploreController(tidal::TidalClient &client, CoverLoader &covers, slint::ComponentHandle<AppWindow> window,
                      SettingsStore &settings);
    void identify(std::string_view user, std::string_view country);
    void open(std::string path);
    void clear(bool sign_out = false);
    tidal::Params params() const;
    tidal::ExploreLink link_for(std::string_view id) const;

  private:
    struct Page {
        std::string title;
        std::vector<tidal::ExploreGroup> groups;
        std::vector<tidal::ExploreLink> links;
        std::shared_ptr<slint::VectorModel<HomeModuleRef>> modules;
    };

    void load(const std::string &path);
    void failed(const std::string &path);
    void publish();
    void changed();
    void edit_group(std::string key);
    void populate_editor();
    const tidal::ExploreGroup *directory(std::string_view path) const;
    ExploreGroupRef build_group(const tidal::ExploreGroup &group, bool expanded);

    tidal::TidalClient &client_;
    CoverLoader &covers_;
    slint::ComponentHandle<AppWindow> window_;
    SettingsStore &settings_;
    FeedController<ExploreView> fallback_;
    std::string user_;
    std::string country_;
    std::string current_;
    std::string editing_;
    bool identified_{};
    std::uint64_t generation_{};
    ExplorePreferences preferences_;
    std::vector<std::string> editing_keys_;
    std::map<std::string, Page, std::less<>> pages_;
    std::set<std::string> pending_;
    std::map<std::string, float> positions_;
};

} // namespace slidal
