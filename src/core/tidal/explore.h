#pragma once

#include "core/tidal/home_feed.h"

namespace slidal::tidal
{

inline constexpr std::string_view explore_root = "pages/explore";

struct ExploreTile {
    std::string path;
    std::string title;
    std::string icon;
    std::string artwork;
    std::string action;
};

struct ExploreGroup {
    std::string key;
    std::string title;
    std::string directory;
    std::size_t total{};
    std::vector<ExploreTile> tiles;
};

struct ExploreLink {
    std::string path;
    std::string type;
    std::size_t offset{};
    std::size_t total{};
};

struct ExploreShelf {
    HomeSection section;
    ExploreLink more;
};

struct ExplorePage {
    std::string title;
    std::vector<ExploreGroup> groups;
    std::vector<ExploreShelf> shelves;
};

bool is_explore_page(std::string_view path);
Params explore_params(std::string locale, const std::string &country);
std::optional<ExplorePage> parse_explore(simdjson::dom::element root);
std::optional<HomeItems> parse_explore_items(simdjson::dom::element root, std::string_view type);

} // namespace slidal::tidal
