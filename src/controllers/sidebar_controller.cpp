#include "sidebar_controller.h"

#include <algorithm>
#include <any>
#include <array>
#include <iterator>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace slidal
{
namespace
{
using Rows = std::vector<SidebarEntry>;
using Groups = std::array<Rows, 3>;
using Folders = std::shared_ptr<slint::Model<FolderRef>>;
using Playlists = std::shared_ptr<slint::Model<PlaylistRef>>;
using Action = slint::language::DragAction;

Groups sidebar_groups(const Folders &folders, const Playlists &playlists, std::string_view user,
                      const SidebarPreferences &preferences)
{
    Groups groups;
    const std::unordered_set<std::string_view> hidden(preferences.hidden.begin(), preferences.hidden.end());
    std::unordered_map<std::string_view, size_t> ranks;
    for (size_t i = 0; i < preferences.order.size(); ++i)
        ranks.emplace(preferences.order[i], i);

    auto add = [&](Rows &group, const std::string &parent, const std::string &id, SidebarItemKind kind, int index) {
        const auto key = parent + "/" + id;
        group.push_back({slint::SharedString{key}, slint::SharedString{parent}, kind, index, hidden.contains(key)});
    };
    // Destination indices refer to the translated entries in SidebarDestinations.
    int index = 0;
    for (const char *id : {"home", "feed", "explore", "uploads", "library", "collection"})
        add(groups[0], "nav", id, SidebarItemKind::Destination, index++);
    for (const char *id : {"mixes", "playlists", "albums", "tracks", "profiles", "videos"})
        add(groups[1], "library", id, SidebarItemKind::Destination, index++);
    const std::string collection = "collection/" + std::string(user);
    for (size_t i = 0; folders && i < folders->row_count(); ++i) {
        if (auto folder = folders->row_data(i))
            add(groups[2], collection, "folder/" + std::string(folder->id), SidebarItemKind::Folder, static_cast<int>(i));
    }
    for (size_t i = 0; playlists && i < playlists->row_count(); ++i) {
        if (auto playlist = playlists->row_data(i))
            add(groups[2], collection, "playlist/" + std::string(playlist->id), SidebarItemKind::Playlist, static_cast<int>(i));
    }
    auto rank = [&](const SidebarEntry &row) {
        const auto found = ranks.find(std::string_view(row.key));
        return found == ranks.end() ? preferences.order.size() : found->second;
    };
    for (auto &group : groups)
        std::stable_sort(group.begin(), group.end(), [&](const auto &a, const auto &b) { return rank(a) < rank(b); });
    return groups;
}

bool valid_drop(const SidebarEntry *source, const SidebarEntry &target)
{
    return source && !target.key.empty() && source->group == target.group && source->key != target.key;
}
} // namespace

SidebarController::SidebarController(slint::ComponentHandle<AppWindow> window, SidebarPreferences preferences, Save save)
    : window_(std::move(window)), preferences_(std::move(preferences)), save_(std::move(save))
{
    // Include Uploads in pre-existing custom orders before the next drag saves them.
    auto &order = preferences_.order;
    const auto explore = std::find(order.begin(), order.end(), "nav/explore");
    if (explore != order.end() && std::find(order.begin(), order.end(), "nav/uploads") == order.end())
        order.insert(std::next(explore), "nav/uploads");

    auto &state = window_->global<SidebarState>();
    state.set_library_open(preferences_.library_open);
    state.on_project([this](const Folders &folders, const Playlists &playlists, const slint::SharedString &user,
                            int /* collection size */, bool editing, bool library_open, int /* revision */) {
        const auto groups = sidebar_groups(folders, playlists, user, preferences_);
        Rows rows;
        for (const auto &parent : groups[0]) {
            if (parent.hidden && !editing)
                continue;
            rows.push_back(parent);
            const Rows *children = nullptr;
            if (parent.key == "nav/library" && (editing || library_open))
                children = &groups[1];
            if (parent.key == "nav/collection") {
                children = &groups[2];
                if (children->empty()) {
                    SidebarEntry status{};
                    status.kind = SidebarItemKind::Status;
                    rows.push_back(status);
                }
            }
            if (children)
                std::copy_if(children->begin(), children->end(), std::back_inserter(rows),
                             [editing](const auto &child) { return editing || !child.hidden; });
        }
        return std::make_shared<slint::VectorModel<SidebarEntry>>(std::move(rows));
    });
    state.on_playlist_targets([this](const slint::SharedString &source_id) {
        auto targets = std::make_shared<slint::VectorModel<PlaylistRef>>();
        const auto &library = window_->global<Library>();
        const auto user = library.get_user_id();
        if (user.empty())
            return targets;

        const auto &sidebar = window_->global<SidebarState>();
        const auto playlists = library.get_playlists();
        const auto rows = sidebar.invoke_project(library.get_folders(), playlists, user,
                                                  0, false, false, sidebar.get_revision());
        for (size_t i = 0; i < rows->row_count() && targets->row_count() < 5; ++i) {
            const auto row = rows->row_data(i);
            if (!row || row->kind != SidebarItemKind::Playlist)
                continue;
            const auto playlist = playlists->row_data(row->source_index);
            if (playlist && playlist->owner_id == user && !playlist->id.empty() && playlist->id != source_id)
                targets->push_back(*playlist);
        }
        return targets;
    });
    state.on_drag_data([](const SidebarEntry &entry) {
        slint::DataTransfer data;
        if (!entry.key.empty())
            data.set_user_data(entry);
        return data;
    });
    state.on_accept_drop([](const slint::language::DropEvent &event, const SidebarEntry &target) {
        const auto data = event.data.user_data();
        return valid_drop(std::any_cast<SidebarEntry>(&data), target) ? Action::Move : Action::None;
    });
    state.on_drop_entry([this](const slint::language::DropEvent &event, const SidebarEntry &target, bool after) {
        const auto data = event.data.user_data();
        const auto *source = std::any_cast<SidebarEntry>(&data);
        if (valid_drop(source, target))
            move(*source, target, after);
    });
    state.on_toggle_hidden([this](const slint::SharedString &key) {
        if (key.empty())
            return;
        if (!std::erase(preferences_.hidden, std::string(key)))
            preferences_.hidden.emplace_back(key);
        changed();
    });
    state.on_toggle_library([this] {
        preferences_.library_open = !preferences_.library_open;
        window_->global<SidebarState>().set_library_open(preferences_.library_open);
        if (save_)
            save_(preferences_);
    });
}

void SidebarController::move(const SidebarEntry &source, const SidebarEntry &target, bool after)
{
    const auto &library = window_->global<Library>();
    auto groups = sidebar_groups(library.get_folders(), library.get_playlists(), library.get_user_id(), preferences_);
    for (const auto &group : groups) {
        if (group.empty() || group.front().group != source.group)
            continue;
        std::unordered_set<std::string_view> known(preferences_.order.begin(), preferences_.order.end());
        std::vector<std::string> order = preferences_.order;
        bool has_source = false;
        bool has_target = false;
        for (const auto &row : group) {
            has_source |= row.key == source.key;
            has_target |= row.key == target.key;
            if (!known.contains(std::string_view(row.key)))
                order.emplace_back(row.key);
        }
        if (!has_source || !has_target)
            return;
        std::erase(order, std::string(source.key));
        const auto position = std::find(order.begin(), order.end(), std::string(target.key));
        order.insert(position + (after ? 1 : 0), std::string(source.key));
        preferences_.order = std::move(order);
        changed();
        return;
    }
}

void SidebarController::changed()
{
    if (save_)
        save_(preferences_);
    auto &state = window_->global<SidebarState>();
    state.set_revision(state.get_revision() + 1);
}
} // namespace slidal
