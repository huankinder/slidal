#pragma once

#include "app-window.h"

#include "controllers/cover_loader.h"
#include "core/tidal/client.h"
#include "core/tidal/models.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <set>
#include <string>
#include <vector>

namespace slidal
{

class DynamicFeedLoader
{
  public:
    using ModulesReady = std::function<void(std::shared_ptr<slint::Model<HomeModuleRef>>)>;
    using Failed = std::function<void(tidal::Error)>;

    DynamicFeedLoader(tidal::TidalClient &client, CoverLoader &covers, std::string page_type);

    void load(ModulesReady on_ready, Failed on_error, bool more = false);
    bool has_more() const { return !page_id_.empty() && !next_cursor_.empty(); }
    bool busy() const { return busy_; }
    void clear();

  private:
    struct Load {
        std::uint64_t generation{0};
        std::vector<tidal::DynamicModule> modules;
        std::vector<std::size_t> missing;
        std::size_t next_missing{};
        std::size_t pending{0};
        ModulesReady on_ready;
        Failed on_error;
    };

    void accept_page(const std::shared_ptr<Load> &load, std::vector<tidal::DynamicModule> modules, std::string cursor);
    void fetch_missing_items(const std::shared_ptr<Load> &load);
    [[nodiscard]] std::shared_ptr<slint::VectorModel<HomeModuleRef>>
    build_modules(const Load &load);

    tidal::TidalClient &client_;
    CoverLoader &covers_;
    std::string page_type_;
    std::string refresh_seed_;
    std::uint64_t generation_{0};
    bool busy_{};
    std::string page_id_;
    std::string next_cursor_;
    std::set<std::string> cursors_;
    std::set<std::string> module_ids_;
    std::shared_ptr<slint::VectorModel<HomeModuleRef>> cached_;
};

} // namespace slidal
