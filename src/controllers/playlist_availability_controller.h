#pragma once

#include "app-window.h"
#include "core/tidal/client.h"
#include "core/tidal/playlist_availability.h"

#include <memory>

namespace slidal
{

class SettingsStore;

class PlaylistAvailabilityController
{
  public:
    PlaylistAvailabilityController(tidal::TidalClient &client, const SettingsStore &settings,
                                   slint::ComponentHandle<AppWindow> window);

  private:
    struct Scan;
    using Request = std::shared_ptr<Scan>;

    void start();
    bool active(const Request &request) const;
    void read_page(const Request &request, std::string cursor);
    void check_missing(const Request &request);
    void verify_entries(const Request &request);
    void check_playback(const Request &request, int id, tidal::StreamingQuality quality, std::function<void()> resume);
    void publish(const Request &request);
    void find_matches(const Request &request, std::string cursor = {});
    void apply_matches(const Request &request, const std::shared_ptr<tidal::RecordingPage> &page);
    void stop_lookups(const Request &request);

    tidal::TidalClient &client_;
    const SettingsStore &settings_;
    slint::ComponentHandle<AppWindow> window_;
    Request current_;
};

} // namespace slidal
