#pragma once

#include "app-window.h"
#include "core/tidal/client.h"
#include "core/tidal/playlist_availability.h"

#include <memory>

namespace slidal
{

class PlaylistAvailabilityController
{
  public:
    PlaylistAvailabilityController(tidal::TidalClient &client, slint::ComponentHandle<AppWindow> window);

  private:
    struct Scan;
    using Request = std::shared_ptr<Scan>;

    void start();
    bool active(const Request &request) const;
    void read_page(const Request &request, std::string cursor);
    void check_missing(const Request &request);
    void publish(const Request &request);
    void find_matches(const Request &request, std::string cursor = {});
    void stop_lookups(const Request &request);

    tidal::TidalClient &client_;
    slint::ComponentHandle<AppWindow> window_;
    Request current_;
};

} // namespace slidal
