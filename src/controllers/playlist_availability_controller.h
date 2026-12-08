#pragma once

#include "app-window.h"
#include "core/tidal/client.h"
#include "core/tidal/playlist_availability.h"

#include <memory>

namespace slidal
{

class SettingsStore;
class LibraryController;

class PlaylistAvailabilityController
{
  public:
    PlaylistAvailabilityController(tidal::TidalClient &client, SettingsStore &settings, LibraryController &library,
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
    void note_rate_limit(const tidal::Error &error);
    bool cooling_down();
    void try_fix();
    void search_next(const Request &request);
    bool show_candidates(const Request &request, size_t index, const std::vector<tidal::Track> &tracks);
    void replace(int index, int candidate);
    void write_repair(const Request &request, size_t index, int candidate);
    void remove_original(const Request &request, size_t index);
    void write_status(const Request &request, std::string_view message);

    SettingsStore &settings_;
    LibraryController &library_;
    slint::ComponentHandle<AppWindow> window_;
    std::chrono::steady_clock::time_point retry_at_{};
    Request current_;
};

} // namespace slidal
