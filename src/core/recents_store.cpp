#include "core/recents_store.h"

#include "core/app_paths.h"
#include "core/tidal/json.h"
#include "core/tidal/json_api.h"

#include <simdjson.h>

#include <fstream>
#include <sstream>
#include <utility>

namespace slidal
{

namespace
{

constexpr std::size_t k_recents_cap = 10;

std::string kind_name(tidal::MediaCardKind kind)
{
    switch (kind) {
    case tidal::MediaCardKind::album:
        return "album";
    case tidal::MediaCardKind::artist:
        return "artist";
    case tidal::MediaCardKind::playlist:
        return "playlist";
    case tidal::MediaCardKind::video:
        return "video";
    case tidal::MediaCardKind::track:
        return "track";
    case tidal::MediaCardKind::folder:
        return "folder";
    case tidal::MediaCardKind::mix:
        return "mix";
    }
    return "track";
}

std::optional<tidal::MediaCardKind> kind_from_name(std::string_view name)
{
    if (name == "album")
        return tidal::MediaCardKind::album;
    if (name == "artist")
        return tidal::MediaCardKind::artist;
    if (name == "playlist")
        return tidal::MediaCardKind::playlist;
    if (name == "video")
        return tidal::MediaCardKind::video;
    if (name == "track")
        return tidal::MediaCardKind::track;
    if (name == "folder")
        return tidal::MediaCardKind::folder;
    if (name == "mix")
        return tidal::MediaCardKind::mix;
    return std::nullopt;
}

std::string read_file(const std::filesystem::path &path)
{
    std::ifstream stream(path, std::ios::binary);
    if (!stream)
        return {};
    std::ostringstream buffer;
    buffer << stream.rdbuf();
    return buffer.str();
}

} // namespace

RecentSearchStore::RecentSearchStore() : path_(recent_searches_file())
{
    if (path_.empty())
        return;
    std::error_code ec;
    std::filesystem::create_directories(path_.parent_path(), ec);
    load();
}

void RecentSearchStore::load()
{
    if (path_.empty())
        return;

    const std::string body = read_file(path_);
    if (body.empty())
        return;

    simdjson::dom::parser parser;
    simdjson::dom::element root;
    if (parser.parse(body).get(root) != simdjson::SUCCESS)
        return;

    const auto items = tidal::json::array(root, "recents");
    if (!items)
        return;

    for (auto item : *items) {
        RecentSearch entry;
        entry.query = tidal::json::str(item, "query");
        entry.id = tidal::json::str(item, "id");
        entry.title = tidal::json::str(item, "title");
        entry.subtitle = tidal::json::str(item, "subtitle");
        entry.cover_url = tidal::json::str(item, "cover_url");
        entry.is_explicit = tidal::json::boolean(item, "explicit");
        if (const auto kind = kind_from_name(tidal::json::str(item, "kind")))
            entry.kind = *kind;
        if (!entry.id.empty())
            entry.key = kind_name(entry.kind) + ":" + entry.id;
        else if (!entry.query.empty())
            entry.key = "query:" + entry.query;
        if (tidal::json::str(item, "key") == entry.id
            && ((entry.kind == tidal::MediaCardKind::track && entry.subtitle == "Song")
                || (entry.kind == tidal::MediaCardKind::playlist && entry.subtitle == "Playlist")))
            entry.subtitle.clear();
        if (!entry.key.empty())
            recents_.push_back(std::move(entry));
    }
}

void RecentSearchStore::save() const
{
    if (path_.empty())
        return;

    const auto body = tidal::json::emit([&](tidal::json::Writer &w) {
        w.arr("recents", [&](tidal::json::Writer &items) {
            for (const auto &entry : recents_) {
                items.obj_item([&](tidal::json::Writer &row) {
                    row.kv("key", entry.key);
                    row.kv("query", entry.query);
                    row.kv("id", entry.id);
                    row.kv("title", entry.title);
                    row.kv("subtitle", entry.subtitle);
                    row.kv("cover_url", entry.cover_url);
                    row.kv("explicit", entry.is_explicit);
                    row.kv("kind", kind_name(entry.kind));
                });
            }
        });
    });

    const std::filesystem::path tmp = path_.string() + ".tmp";
    {
        std::ofstream stream(tmp, std::ios::binary | std::ios::trunc);
        if (!stream)
            return;
        stream.write(body.data(), static_cast<std::streamsize>(body.size()));
    }
    std::error_code ec;
    std::filesystem::rename(tmp, path_, ec);
}

void RecentSearchStore::record_term(std::string_view query)
{
    if (query.empty())
        return;

    RecentSearch entry;
    entry.key = "query:" + std::string{query};
    remove_duplicates(entry.key);
    entry.query = std::string{query};
    entry.title = std::string{query};
    recents_.insert(recents_.begin(), std::move(entry));

    if (recents_.size() > k_recents_cap)
        recents_.resize(k_recents_cap);
    save();
}

void RecentSearchStore::record_item(const tidal::MediaCard &card)
{
    if (card.id.empty())
        return;

    RecentSearch entry;
    entry.key = kind_name(card.kind) + ":" + card.id;
    remove_duplicates(entry.key);
    entry.id = card.id;
    entry.title = card.title;
    entry.subtitle = card.subtitle;
    entry.cover_url = tidal::cover_url(card.cover, 160);
    entry.kind = card.kind;
    entry.is_explicit = card.is_explicit;
    recents_.insert(recents_.begin(), std::move(entry));

    if (recents_.size() > k_recents_cap)
        recents_.resize(k_recents_cap);
    save();
}

void RecentSearchStore::remove_duplicates(std::string_view key)
{
    std::erase_if(recents_, [key](const RecentSearch &entry) { return entry.key == key; });
}

void RecentSearchStore::remove(std::string_view key)
{
    const std::size_t before = recents_.size();
    remove_duplicates(key);
    if (recents_.size() != before)
        save();
}

void RecentSearchStore::clear()
{
    if (recents_.empty())
        return;
    recents_.clear();
    save();
}

} // namespace slidal
