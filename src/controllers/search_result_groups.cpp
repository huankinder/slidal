#include "search_result_groups.h"

#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace slidal
{
std::shared_ptr<slint::Model<SearchGroup>> group_search_results(const SearchResultsView &view)
{
    using Key = std::pair<MediaKind, std::string>;
    std::map<Key, SearchRowLocation> locations;
    std::map<MediaKind, std::vector<SearchRowLocation>> groups;
    const auto add = [&](MediaKind kind, std::string id, size_t index, bool from_top) {
        const SearchRowLocation row{kind, static_cast<int>(index), from_top};
        const auto [it, inserted] = locations.try_emplace(Key{kind, std::move(id)}, row);
        if (inserted)
            groups[kind].push_back(row);
        return it->second;
    };
    const auto tracks = view.get_tracks();
    for (size_t i = 0; tracks && i < tracks->row_count(); ++i)
        add(MediaKind::Track, std::to_string(tracks->row_data(i)->track.id), i, false);
    for (const auto &model : {view.get_artists(), view.get_albums(), view.get_playlists(), view.get_videos()}) {
        for (size_t i = 0; model && i < model->row_count(); ++i) {
            const auto card = model->row_data(i).value();
            add(card.kind, std::string(card.id), i, false);
        }
    }
    // Prefer the typed result's metadata and cover; keep top-only hits reachable in their category too.
    auto &top = groups[MediaKind::None];
    std::set<Key> ranked;
    const auto hits = view.get_ranked_hits();
    for (size_t i = 0; hits && i < hits->row_count(); ++i) {
        const auto hit = hits->row_data(i).value();
        const std::string id{hit.id};
        if (!id.empty() && ranked.emplace(hit.kind, id).second)
            top.push_back(add(hit.kind, id, i, true));
    }
    constexpr MediaKind order[]{MediaKind::None, MediaKind::Track, MediaKind::Artist, MediaKind::Album,
                                MediaKind::Playlist, MediaKind::Video};
    if (top.empty()) {
        for (size_t i = 0; i < 3; ++i)
            for (auto kind : order)
                if (kind != MediaKind::None && i < groups[kind].size())
                    top.push_back(groups[kind][i]);
    }
    std::vector<SearchGroup> index;
    for (auto kind : order) {
        auto &rows = groups[kind];
        if (!rows.empty())
            index.push_back({kind, std::make_shared<slint::VectorModel<SearchRowLocation>>(std::move(rows))});
    }
    return std::make_shared<slint::VectorModel<SearchGroup>>(std::move(index));
}

} // namespace slidal
