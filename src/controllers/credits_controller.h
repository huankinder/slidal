#pragma once

#include "app-window.h"
#include "core/tidal/client.h"
#include "core/tidal/credits.h"

#include <deque>

namespace slidal
{

std::shared_ptr<slint::Model<CreditRole>> credit_roles(const tidal::TrackCredits &track);

class CreditsController
{
  public:
    CreditsController(tidal::TidalClient &client, slint::ComponentHandle<AppWindow> window);

    void open(bool album, std::string id, std::string_view title);
    void close();
    void retry();

  private:
    struct Request {
        std::string id;
        std::string cursor;
        std::optional<std::size_t> track_index;
    };

    void load_next();
    void fail(Request request);
    void publish(std::size_t index, bool incomplete);

    tidal::TidalClient &client_;
    slint::ComponentHandle<AppWindow> window_;
    std::shared_ptr<slint::VectorModel<CreditSection>> sections_;
    std::vector<tidal::TrackCredits> tracks_;
    std::deque<Request> pending_;
    std::deque<Request> failed_;
    std::uint64_t generation_{0};
};

}
