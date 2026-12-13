#include "controllers/playlist_snapshot.h"
#include "controllers/playback_snapshot.h"

#include "core/tidal/json.h"

#include <fstream>
#include <map>
#include <random>
#include <string>
#include <utility>

namespace slidal
{
namespace
{
namespace json = tidal::json;

void write_track(json::Writer &w, const Track &t)
{
    w.kv("id", t.id);
    w.kv("title", t.title);
    w.kv("version", t.version);
    w.kv("album", t.album);
    w.kv("albumId", t.album_id);
    w.kv("cover", t.cover_url);
    w.kv("duration", t.duration);
    w.kv("bpm", t.bpm);
    w.kv("key", t.musical_key);
    w.kv("camelot", t.camelot_key);
    w.kv("keyColor", t.key_color_index);
    w.kv("explicit", t.is_explicit);
    w.kv("explicitKnown", t.explicit_rating_known);
    w.kv("atmos", t.is_dolby_atmos);
    w.kv("upload", t.is_uploaded);
    w.kv("video", t.is_video);
    w.kv("trackNumber", t.track_number);
    w.kv("disc", t.disc_number);
    w.kv("discStart", t.disc_start);
    w.arr("artists", [&](json::Writer &artists) {
        for (std::size_t i = 0; t.artists && i < t.artists->row_count(); ++i) {
            const auto artist = t.artists->row_data(i).value();
            artists.obj_item([&](json::Writer &a) {
                a.kv("id", artist.id);
                a.kv("name", artist.name);
            });
        }
    });
}

void write_song(json::Writer &w, const Song &song)
{
    write_track(w, song.track);
    w.kv("itemId", song.item_id);
    w.kv("storedId", song.stored_media_id);
    w.kv("storedVideo", song.stored_is_video);
    w.kv("added", song.added_at);
    w.kv("date", song.date_added);
}

std::optional<Track> read_track(simdjson::dom::element item)
{
    const auto artists = json::array(item, "artists");
    if (!artists || !json::field(item, "id") || !json::field(item, "title"))
        return std::nullopt;
    const auto text = [&](std::string_view key) { return slint::SharedString{json::str(item, key)}; };
    const auto number = [&](std::string_view key) { return static_cast<int>(json::integer(item, key)); };
    Track t{};
    t.id = number("id");
    t.title = text("title");
    t.version = text("version");
    t.album = text("album");
    t.album_id = number("albumId");
    t.cover_url = text("cover");
    t.duration = number("duration");
    t.bpm = number("bpm");
    t.musical_key = text("key");
    t.camelot_key = text("camelot");
    t.key_color_index = number("keyColor");
    t.is_explicit = json::boolean(item, "explicit");
    t.explicit_rating_known = t.is_explicit || json::boolean(item, "explicitKnown");
    t.is_dolby_atmos = json::boolean(item, "atmos");
    t.is_uploaded = json::boolean(item, "upload");
    t.is_video = json::boolean(item, "video");
    t.track_number = number("trackNumber");
    t.disc_number = number("disc");
    t.disc_start = json::boolean(item, "discStart");
    std::vector<ArtistRef> credits;
    for (auto artist : *artists) {
        credits.push_back({static_cast<int>(json::integer(artist, "id")), slint::SharedString{json::str(artist, "name")}});
    }
    t.artists = std::make_shared<slint::VectorModel<ArtistRef>>(std::move(credits));
    return t;
}

std::optional<Song> read_song(simdjson::dom::element item)
{
    auto track = read_track(item);
    if (!track)
        return std::nullopt;
    Song song{};
    song.track = std::move(*track);
    song.item_id = slint::SharedString{json::str(item, "itemId")};
    song.stored_media_id = slint::SharedString{json::str(item, "storedId")};
    song.stored_is_video = json::boolean(item, "storedVideo");
    song.added_at = static_cast<int>(json::integer(item, "added"));
    song.date_added = slint::SharedString{json::str(item, "date")};
    return song;
}

bool replace_snapshot(const std::filesystem::path &path, std::string_view bytes)
{
    std::error_code ec;
    std::filesystem::create_directories(path.parent_path(), ec);
    if (ec || bytes.empty())
        return false;
    auto temporary = path;
    temporary += "." + std::to_string(std::random_device{}()) + ".tmp";
    std::ofstream out(temporary, std::ios::binary | std::ios::trunc);
    out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    out.close();
    if (out) {
        std::filesystem::rename(temporary, path, ec);
        if (!ec)
            return true;
    }
    std::filesystem::remove(temporary, ec);
    return false;
}
} // namespace

PlaylistSnapshotStore::PlaylistSnapshotStore(std::filesystem::path directory) : directory_(std::move(directory)) {}

std::filesystem::path PlaylistSnapshotStore::path_for(std::string_view user, std::string_view playlist) const
{
    const auto valid = [](std::string_view id) {
        return !id.empty() && id.size() <= 128 &&
            id.find_first_not_of("0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ-_") == id.npos;
    };
    if (directory_.empty() || !valid(user) || !valid(playlist))
        return {};
    return directory_ / ("user-" + std::string{user}) / ("playlist-" + std::string{playlist} + ".json");
}

std::optional<PlaylistSnapshot> PlaylistSnapshotStore::load(std::string_view user, std::string_view playlist) const
{
    const auto path = path_for(user, playlist);
    if (path.empty())
        return std::nullopt;
    std::ifstream input(path, std::ios::binary | std::ios::ate);
    const auto size = input.tellg();
    if (size <= 0)
        return std::nullopt;
    std::string bytes(static_cast<std::size_t>(size), '\0');
    input.seekg(0);
    if (!input.read(bytes.data(), static_cast<std::streamsize>(bytes.size())))
        return std::nullopt;
    simdjson::dom::parser parser;
    simdjson::dom::element root;
    if (parser.parse(bytes).get(root) || json::integer(root, "format") != 1
        || json::str(root, "user") != user || json::str(root, "playlist") != playlist)
        return std::nullopt;
    const auto rows = json::array(root, "songs");
    if (!rows || static_cast<std::int64_t>(rows->size()) != json::integer(root, "count", -1))
        return std::nullopt;
    PlaylistSnapshot result{json::integer(root, "modifiedAt"), {}};
    result.songs.reserve(rows->size());
    for (auto row : *rows) {
        auto song = read_song(row);
        if (!song)
            return std::nullopt;
        song->order = static_cast<int>(result.songs.size());
        result.songs.push_back(std::move(*song));
    }
    return result;
}

bool PlaylistSnapshotStore::save(std::string_view user, std::string_view playlist,
                                 std::int64_t modified_at, std::span<const Song> songs) const
{
    const auto path = path_for(user, playlist);
    if (path.empty())
        return false;
    const auto bytes = json::emit([&](json::Writer &w) {
        w.kv("format", 1);
        w.kv("user", user);
        w.kv("playlist", playlist);
        w.kv("modifiedAt", modified_at);
        w.kv("count", songs.size());
        w.arr("songs", [&](json::Writer &list) {
            for (const auto &song : songs)
                list.obj_item([&](json::Writer &entry) { write_song(entry, song); });
        });
    });
    return replace_snapshot(path, bytes);
}

bool PlaylistSnapshotStore::contains(std::string_view user, std::string_view playlist) const
{
    const auto path = path_for(user, playlist);
    std::error_code ec;
    return !path.empty() && std::filesystem::is_regular_file(path, ec);
}

void PlaylistSnapshotStore::erase(std::string_view user, std::string_view playlist) const
{
    const auto path = path_for(user, playlist);
    std::error_code ec;
    if (!path.empty())
        std::filesystem::remove(path, ec);
}

bool PlaybackSnapshot::save(const std::filesystem::path &path, std::string_view user) const
{
    if (path.empty() || user.empty() || current.id <= 0 || current.is_video)
        return false;

    // The same song can occur repeatedly and in several different play orders.
    std::map<std::pair<int, bool>, std::size_t> indices;
    std::vector<const Track *> tracks;
    const auto index_of = [&](const Track &track) {
        const auto [it, inserted] = indices.try_emplace(std::pair{track.id, track.is_video}, tracks.size());
        if (inserted)
            tracks.push_back(&track);
        return it->second;
    };
    const auto bytes = json::emit([&](json::Writer &w) {
        w.kv("format", 1);
        w.kv("user", user);
        w.kv("current", index_of(current));
        w.kv("positionMs", position_ms);
        w.kv("sourceKind", static_cast<int>(source.kind));
        w.kv("sourceId", source.id);
        w.kv("sourceTitle", source.title);
        w.kv("manualCount", manual_count);
        w.kv("shuffled", shuffled);
        w.kv("repeat", static_cast<int>(repeat));
        const auto write_order = [&](std::string_view key, const auto &order) {
            w.arr(key, [&](json::Writer &list) {
                for (const auto &track : order)
                    list.item(index_of(track));
            });
        };
        write_order("queue", queue);
        write_order("context", context);
        write_order("preceding", preceding);
        write_order("history", history);
        w.arr("tracks", [&](json::Writer &list) {
            for (const auto *track : tracks)
                list.obj_item([&](json::Writer &entry) { write_track(entry, *track); });
        });
    });
    return replace_snapshot(path, bytes);
}

std::optional<PlaybackSnapshot> PlaybackSnapshot::load(const std::filesystem::path &path, std::string_view user)
{
    if (path.empty() || user.empty())
        return std::nullopt;
    std::ifstream input(path, std::ios::binary | std::ios::ate);
    const auto size = input.tellg();
    if (size <= 0 || size > 64 * 1024 * 1024)
        return std::nullopt;
    std::string bytes(static_cast<std::size_t>(size), '\0');
    input.seekg(0);
    if (!input.read(bytes.data(), static_cast<std::streamsize>(bytes.size())))
        return std::nullopt;

    simdjson::dom::parser parser;
    simdjson::dom::element root;
    if (parser.parse(bytes).get(root) || json::integer(root, "format") != 1 || json::str(root, "user") != user)
        return std::nullopt;
    const auto rows = json::array(root, "tracks");
    const auto current_index = json::integer(root, "current", -1);
    const auto kind = json::integer(root, "sourceKind", -1);
    const auto repeat = json::integer(root, "repeat", -1);
    if (!rows || current_index < 0 || current_index >= static_cast<std::int64_t>(rows->size())
        || kind < 0 || kind > static_cast<int>(PlaybackContext::Feed)
        || repeat < 0 || repeat > static_cast<int>(RepeatMode::One))
        return std::nullopt;

    std::vector<Track> tracks;
    tracks.reserve(rows->size());
    for (auto item : *rows) {
        auto track = read_track(item);
        if (!track || track->id <= 0 || track->duration < 0)
            return std::nullopt;
        tracks.push_back(std::move(*track));
    }
    PlaybackSnapshot state;
    state.current = tracks[current_index];
    if (state.current.is_video)
        return std::nullopt;
    const auto position = json::integer(root, "positionMs");
    if (position > 0 && position < std::int64_t{state.current.duration} * 1000)
        state.position_ms = position;
    state.source.kind = static_cast<PlaybackContext>(kind);
    state.source.id = slint::SharedString{json::str(root, "sourceId")};
    state.source.title = slint::SharedString{json::str(root, "sourceTitle")};
    state.shuffled = json::boolean(root, "shuffled");
    state.repeat = static_cast<RepeatMode>(repeat);
    const auto read_order = [&](std::string_view key, auto &order) {
        const auto list = json::array(root, key);
        if (!list || list->size() > 100000)
            return false;
        for (auto item : *list) {
            std::uint64_t index;
            if (item.get_uint64().get(index) || index >= tracks.size())
                return false;
            order.push_back(tracks[index]);
        }
        return true;
    };
    if (!read_order("queue", state.queue) || !read_order("context", state.context)
        || !read_order("preceding", state.preceding) || !read_order("history", state.history))
        return std::nullopt;
    const auto manual = json::integer(root, "manualCount", -1);
    if (manual < 0 || manual > static_cast<std::int64_t>(state.queue.size()))
        return std::nullopt;
    state.manual_count = static_cast<int>(manual);
    return state;
}
} // namespace slidal
