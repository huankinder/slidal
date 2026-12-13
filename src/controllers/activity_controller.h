#pragma once

#include "app-window.h"
#include "controllers/activity_rows.h"
#include "controllers/cover_loader.h"
#include "core/tidal/activity.h"
#include <array>
#include <map>
#include <set>

namespace slidal
{
class ActivityController
{
  public:
    ActivityController(tidal::TidalClient &client, CoverLoader &covers, slint::ComponentHandle<AppWindow> window)
        : client_(client), covers_(covers), window_(std::move(window))
    {
        window_->global<ActivityView>().on_project(activity_lines);
        window_->global<ActivityView>().set_rows(rows_);
    }
    void open();
    void mark_all_seen();
    void clear();

  private:
    struct Surface {
        bool busy{}, complete{};
        std::string cursor, seen_through_token;
        std::set<std::string> visited, seen;
    };
    void load(bool inbox);
    void publish();
    void status();
    tidal::TidalClient &client_;
    CoverLoader &covers_;
    slint::ComponentHandle<AppWindow> window_;
    std::array<Surface, 2> surfaces_;
    std::map<std::string, tidal::FeedActivity, std::less<>> entries_;
    std::shared_ptr<slint::VectorModel<ActivityRow>> rows_ =
        std::make_shared<slint::VectorModel<ActivityRow>>();
    unsigned revision_{};
    unsigned generation_{};
    bool started_{}, marking_seen_{}, mark_seen_failed_{};
};
}
