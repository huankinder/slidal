#pragma once

#include "app-window.h"
#include "controllers/cover_loader.h"
#include "core/tidal/client.h"
#include "core/tidal/json_api.h"

#include <thread>

namespace slidal
{

class ArtworkController
{
  public:
    ArtworkController(tidal::TidalClient &client, CoverLoader &covers, slint::ComponentHandle<AppWindow> window);
    ~ArtworkController();

  private:
    struct Renderer;
    void select(int album, bool animate, int loops);
    void show(const tidal::AlbumArtwork &artwork);

    tidal::TidalClient &client_;
    CoverLoader &covers_;
    slint::ComponentHandle<AppWindow> window_;
    int album_{};
    bool animate_{};
    int cached_id_{};
    tidal::AlbumArtwork cached_;
    std::shared_ptr<Renderer> renderer_;
    std::jthread worker_;
};

} // namespace slidal
