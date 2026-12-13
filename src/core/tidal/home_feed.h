#pragma once

#include "core/tidal/models.h"
#include "core/tidal/routes.h"

namespace slidal::tidal
{

struct HomeLink {
    std::string section;
    Params params;
};

struct HomeSection {
    std::string id;
    std::string title;
    std::string category;
    std::string source_key;
    std::string source_label;
    std::string source_prefix;
    std::optional<DynamicItem> source;
    bool shortcuts{};
    bool compact{};
    HomeLink link;
    std::vector<DynamicItem> items;
};

struct HomeFeed {
    std::vector<HomeSection> sections;
    std::string cursor;
};

struct HomeItems {
    std::vector<DynamicItem> items;
    std::size_t received{};
};

std::optional<DynamicItem> parse_media_item(std::string_view type, simdjson::dom::element data);

Route home_route(const HomeLink &link = {});
Params home_params(std::string locale, const std::string &country, const std::string &refresh_id);
std::optional<HomeFeed> parse_home_feed(simdjson::dom::element root);
std::optional<HomeItems> parse_home_items(simdjson::dom::element root);

} // namespace slidal::tidal
