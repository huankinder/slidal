#include "explore.h"

#include <algorithm>
#include <set>

namespace slidal::tidal
{
namespace
{
using Element = simdjson::dom::element;

bool valid_id(std::string_view id)
{
    return !id.empty() && id.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-")
        == std::string_view::npos;
}

std::string artwork_url(std::string id)
{
    // Named icon codes such as "rock" are not image UUIDs.
    if (id.size() != 36 || id.find_first_not_of("0123456789abcdefABCDEF-") != std::string::npos)
        return {};
    std::replace(id.begin(), id.end(), '-', '/');
    return "https://resources.tidal.com/images/" + id + "/550x400.jpg";
}

ExploreGroup parse_group(Element module, Element list, bool featured)
{
    ExploreGroup group;
    group.title = json::str(module, "title");
    if (auto more = json::field(module, "showMore")) {
        const auto path = json::str(*more, "apiPath");
        if (is_explore_page(path))
            group.directory = path;
    }
    const auto items = json::array(list, "items");
    if (!items)
        return group;
    group.total = std::max<std::int64_t>(0, json::integer(list, "totalNumberOfItems"));
    std::set<std::string> seen;
    for (auto item : *items) {
        ExploreTile tile;
        if (featured) {
            tile.action = json::str(item, "type");
            tile.path = json::str(item, "artifactId");
            tile.title = json::str(item, "shortHeader", json::str(item, "header"));
            if (tile.action == "EXTURL") {
                if (!tile.path.starts_with("https://tidal.com/"))
                    continue;
            } else if (!valid_id(tile.path) || (tile.action != "ALBUM" && tile.action != "PLAYLIST"
                       && tile.action != "ARTIST" && tile.action != "VIDEO" && tile.action != "MIX")) {
                continue;
            }
        } else {
            tile.path = json::str(item, "apiPath");
            if (!is_explore_page(tile.path))
                continue;
            tile.title = json::str(item, "title");
            tile.icon = json::str(item, "icon");
            if (tile.title.empty()) {
                tile.title = tile.path.substr(6);
                std::replace(tile.title.begin(), tile.title.end(), '_', ' ');
                for (std::size_t i = 0; i < tile.title.size(); ++i)
                    if ((i == 0 || tile.title[i - 1] == ' ') && tile.title[i] >= 'a' && tile.title[i] <= 'z')
                        tile.title[i] -= 'a' - 'A';
            }
        }
        if (tile.title.empty() || !seen.insert(tile.path).second)
            continue;
        tile.artwork = artwork_url(json::str(item, "imageId"));
        group.tiles.push_back(std::move(tile));
    }
    if (featured)
        group.key = "featured";
    else if (!group.directory.empty())
        group.key = group.directory;
    else if (group.title.empty())
        group.key = "shortcuts";
    else
        group.key = json::str(module, "id", group.title);
    return group;
}
} // namespace

bool is_explore_page(std::string_view path)
{
    return path.starts_with("pages/") && valid_id(path.substr(6));
}

Params explore_params(std::string locale, const std::string &country)
{
    std::replace(locale.begin(), locale.end(), '-', '_');
    return {{"deviceType", "DESKTOP"}, {"locale", std::move(locale)}, {"countryCode", country}};
}

std::optional<HomeItems> parse_explore_items(Element root, std::string_view type)
{
    const auto items = json::array(root, "items");
    if (!items)
        return std::nullopt;
    HomeItems result;
    result.received = items->size();
    for (auto entry : *items) {
        const auto data = json::field(entry, "item");
        if (auto item = parse_media_item(data ? json::str(entry, "type") : type, data.value_or(entry)))
            result.items.push_back(std::move(*item));
    }
    return result;
}

std::optional<ExplorePage> parse_explore(Element root)
{
    const auto rows = json::array(root, "rows");
    if (!rows)
        return std::nullopt;
    ExplorePage page;
    page.title = json::str(root, "title");
    for (auto row : *rows) {
        auto modules = json::array(row, "modules");
        if (!modules)
            continue;
        for (auto module : *modules) {
            auto type = json::str(module, "type");
            const auto list = json::field(module, "pagedList").value_or(module);
            const bool featured = type == "FEATURED_PROMOTIONS" || type == "MULTIPLE_TOP_PROMOTIONS";
            if (featured || type == "PAGE_LINKS" || type == "PAGE_LINKS_CLOUD") {
                auto group = parse_group(module, list, featured);
                if (!group.tiles.empty())
                    page.groups.push_back(std::move(group));
                continue;
            }
            if (!type.ends_with("_LIST"))
                continue;
            type.resize(type.size() - 5);
            auto items = parse_explore_items(list, type);
            if (!items || items->items.empty())
                continue;
            ExploreShelf shelf;
            auto &section = shelf.section;
            section.id = json::str(module, "id");
            section.title = json::str(module, "title");
            section.items = std::move(items->items);
            section.compact = type == "TRACK";
            const auto path = json::str(list, "dataApiPath");
            const auto total = json::integer(list, "totalNumberOfItems");
            if (path.starts_with("pages/data/") && valid_id(path.substr(11)) && total > 0) {
                shelf.more = {path, type, items->received, static_cast<std::size_t>(total)};
            }
            page.shelves.push_back(std::move(shelf));
        }
    }
    std::stable_partition(page.groups.begin(), page.groups.end(), [](const auto &group) {
        return group.key == "shortcuts";
    });
    return page;
}

} // namespace slidal::tidal
