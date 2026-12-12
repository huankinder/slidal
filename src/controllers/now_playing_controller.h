#pragma once

#include "app-window.h"
#include "controllers/cover_loader.h"
#include "core/tidal/client.h"
#include "core/tidal/credits.h"

namespace slidal
{

class NowPlayingController
{
  public:
    NowPlayingController(tidal::TidalClient &client, CoverLoader &covers, slint::ComponentHandle<AppWindow> window);

  private:
    void request(int id, bool credits, bool retry);
    void load_credits(std::string cursor);
    void load_similar();
    void failed(std::uint64_t generation);

    tidal::TidalClient &client_;
    CoverLoader &covers_;
    slint::ComponentHandle<AppWindow> window_;
    std::uint64_t generation_{};
    int track_id_{};
    tidal::TrackCredits credits_;
    bool credits_ready_{};
    bool similar_ready_{};
};

} // namespace slidal
