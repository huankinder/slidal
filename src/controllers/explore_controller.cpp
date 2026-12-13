#include "explore_controller.h"

#include "controllers/home_controller.h"

#include <any>

namespace slidal
{
namespace
{
template <typename Item>
auto ordered(const std::vector<Item> &items, const ExplorePreferences &preferences, auto key)
{
    std::vector<const Item *> result;
    for (const auto &item : items)
        result.push_back(&item);
    if (!preferences.order.empty())
        std::stable_sort(result.begin(), result.end(), [&](const Item *a, const Item *b) {
            return preferences.rank(key(*a)) < preferences.rank(key(*b));
        });
    return result;
}

const auto group_key = [](const tidal::ExploreGroup &group) -> const auto & { return group.key; };
const auto tile_key = [](const tidal::ExploreTile &tile) -> const auto & { return tile.path; };
} // namespace

ExploreController::ExploreController(tidal::TidalClient &client, CoverLoader &covers,
                                     slint::ComponentHandle<AppWindow> window, SettingsStore &settings)
    : client_(client), covers_(covers), window_(std::move(window)), settings_(settings),
      fallback_(client, covers, window_, "HOME_FREE", NavPage::Music)
{
    const auto &view = window_->global<ExploreView>();
    view.on_retry([this] { open(current_); });
    view.on_remember_position([this](const slint::SharedString &path, float y) {
        positions_[std::string{path}] = y;
    });
    view.on_position_for([this](const slint::SharedString &path) {
        auto it = positions_.find(std::string{path});
        return it == positions_.end() ? 0.f : it->second;
    });
    view.on_edit_group([this](const slint::SharedString &key) { edit_group(std::string{key}); });
    view.on_toggle_category([this](const slint::SharedString &key) {
        preferences_.toggle(std::string{key});
        changed();
    });
    view.on_move_category([this](const slint::language::DropEvent &event, const slint::SharedString &key, bool after) {
        const auto data = event.data.user_data();
        if (const auto *source = std::any_cast<HomeCategory>(&data)) {
            preferences_.move(editing_keys_, std::string{source->key}, std::string{key}, after);
            changed();
        }
    });
    view.on_reset_layout([this] {
        if (editing_.empty()) {
            preferences_ = {};
        } else {
            for (const auto &key : editing_keys_) {
                std::erase(preferences_.hidden, key);
                std::erase(preferences_.order, key);
            }
        }
        changed();
    });
}

void ExploreController::identify(std::string_view user, std::string_view country)
{
    user_ = user;
    country_ = country;
    identified_ = true;
    const auto &layouts = settings_.get().explore_layouts;
    const auto found = layouts.find(user_);
    preferences_ = found == layouts.end() ? ExplorePreferences{} : found->second;
    if (!current_.empty())
        load(current_);
}

void ExploreController::clear(bool sign_out)
{
    ++generation_;
    pending_.clear();
    pages_.clear();
    positions_.clear();
    current_.clear();
    editing_.clear();
    editing_keys_.clear();
    fallback_.clear();
    const auto &view = window_->global<ExploreView>();
    view.set_groups(std::make_shared<slint::VectorModel<ExploreGroupRef>>());
    view.set_categories(std::make_shared<slint::VectorModel<HomeCategory>>());
    view.set_customizing(false);
    view.set_editable(false);
    view.set_catalog(false);
    view.set_path({});
    if (sign_out) {
        identified_ = false;
        user_.clear();
        country_.clear();
        preferences_ = {};
    }
}

tidal::Params ExploreController::params() const
{
    return tidal::explore_params(client_.locale(), country_);
}

tidal::ExploreLink ExploreController::link_for(std::string_view id) const
{
    const auto page = pages_.find(current_);
    if (page != pages_.end()) {
        for (std::size_t i = 0; i < page->second.links.size(); ++i)
            if (std::string_view{page->second.modules->row_data(i)->module_id} == id)
                return page->second.links[i];
    }
    return {};
}

const tidal::ExploreGroup *ExploreController::directory(std::string_view path) const
{
    const auto root = pages_.find(tidal::explore_root);
    if (root != pages_.end())
        for (const auto &group : root->second.groups)
            if (group.key == path)
                return &group;
    return nullptr;
}

void ExploreController::open(std::string path)
{
    window_->global<Navigation>().set_page(NavPage::Music);
    const auto &view = window_->global<ExploreView>();
    if (path.empty())
        path = tidal::explore_root;
    if (current_ == path && view.get_catalog() && view.get_error().empty() && !view.get_loading())
        return;
    current_ = std::move(path);
    view.set_catalog(true);
    view.set_overview(current_ == tidal::explore_root);
    view.set_loading(true);
    view.set_error({});
    view.set_has_more(false);
    view.set_load_failed(false);
    view.set_editable(false);
    view.set_title({});
    view.set_groups(std::make_shared<slint::VectorModel<ExploreGroupRef>>());
    view.set_modules(std::make_shared<slint::VectorModel<HomeModuleRef>>());
    if (identified_)
        load(current_);
}

void ExploreController::load(const std::string &path)
{
    if (path != tidal::explore_root && !pages_.contains(tidal::explore_root)) {
        load(std::string{tidal::explore_root});
        return;
    }
    const auto *group = directory(path);
    if (pages_.contains(path) || (group && group->tiles.size() >= group->total)) {
        publish();
        return;
    }
    if (country_.empty() || !tidal::is_explore_page(path)) {
        failed(path);
        return;
    }
    if (!pending_.insert(path).second)
        return;

    client_.get_json<tidal::ExplorePage>(
        {tidal::routes::desktop_base, path, "application/json"}, params(), tidal::parse_explore,
        [this, path, generation = generation_](tidal::ExplorePage data) {
            if (generation != generation_)
                return;
            pending_.erase(path);
            if (data.groups.empty() && data.shelves.empty()) {
                failed(path);
                return;
            }
            if (directory(path)) {
                if (data.groups.empty()) {
                    failed(path);
                    return;
                }
                auto &groups = pages_.at(std::string{tidal::explore_root}).groups;
                for (auto &group : groups) {
                    if (group.key != path)
                        continue;
                    // Directory responses often omit the artwork present in the overview.
                    auto &tiles = data.groups.front().tiles;
                    for (auto &tile : tiles) {
                        auto old = std::ranges::find(group.tiles, tile.path, &tidal::ExploreTile::path);
                        if (old != group.tiles.end() && tile.artwork.empty())
                            tile.artwork = old->artwork;
                    }
                    group.tiles = std::move(tiles);
                    group.total = group.tiles.size();
                }
            } else {
                Page page;
                page.title = std::move(data.title);
                page.groups = std::move(data.groups);
                page.modules = std::make_shared<slint::VectorModel<HomeModuleRef>>();
                for (auto &shelf : data.shelves) {
                    auto row = build_feed_row(covers_, shelf.section);
                    row.native_view_all = true;
                    page.modules->push_back(std::move(row));
                    page.links.push_back(std::move(shelf.more));
                }
                pages_.emplace(path, std::move(page));
            }
            if (path == tidal::explore_root && path != current_) {
                load(current_);
                return;
            }
            if (current_ == path || (current_ == tidal::explore_root && directory(path)))
                publish();
            if (path == tidal::explore_root) {
                // A reordered tile can live beyond the server's initial preview.
                for (const auto &group : pages_.at(path).groups) {
                    if (group.directory.empty() || group.tiles.size() >= group.total || preferences_.is_hidden(group.key))
                        continue;
                    const bool customized = std::ranges::any_of(group.tiles, [this](const auto &tile) {
                        return preferences_.is_hidden(tile.path) || std::ranges::find(preferences_.order, tile.path)
                            != preferences_.order.end();
                    });
                    if (customized)
                        load(group.directory);
                }
            }
        },
        [this, path, generation = generation_](tidal::Error) {
            if (generation == generation_) {
                pending_.erase(path);
                failed(path);
            }
        });
}

void ExploreController::failed(const std::string &path)
{
    const auto &view = window_->global<ExploreView>();
    if (path == tidal::explore_root) {
        view.set_catalog(false);
        fallback_.load();
    } else if (view.get_customizing() && editing_ == path) {
        view.set_directory_loading(false);
        view.set_directory_failed(true);
    } else if (current_ == path) {
        view.set_error(window_->global<UiMessages>().invoke_could_not_load_explore());
        view.set_loading(false);
    }
}

void ExploreController::changed()
{
    settings_.set_explore_preferences(user_, preferences_);
    publish();
}

void ExploreController::edit_group(std::string key)
{
    editing_ = std::move(key);
    populate_editor();
    const auto *group = directory(editing_);
    if (group && group->tiles.size() < group->total) {
        window_->global<ExploreView>().set_directory_loading(true);
        load(editing_);
    }
}

void ExploreController::populate_editor()
{
    const auto root = pages_.find(tidal::explore_root);
    if (root == pages_.end())
        return;
    const auto &view = window_->global<ExploreView>();
    std::vector<HomeCategory> categories;
    editing_keys_.clear();
    auto add = [&](const std::string &key, const std::string &title) {
        editing_keys_.push_back(key);
        categories.push_back({slint::SharedString{key}, slint::SharedString{title}, preferences_.is_hidden(key)});
    };
    if (const auto *group = directory(editing_)) {
        view.set_editing_title(slint::SharedString{group->title});
        for (auto tile : ordered(group->tiles, preferences_, tile_key))
            add(tile->path, tile->title);
    } else {
        for (auto group : ordered(root->second.groups, preferences_, group_key))
            add(group->key, group->title);
    }
    view.set_editing_group(slint::SharedString{editing_});
    view.set_directory_loading(pending_.contains(editing_));
    view.set_directory_failed(false);
    view.set_categories(std::make_shared<slint::VectorModel<HomeCategory>>(std::move(categories)));
}

ExploreGroupRef ExploreController::build_group(const tidal::ExploreGroup &group, bool expanded)
{
    ExploreGroupRef row{};
    row.key = slint::SharedString{group.key};
    row.title = slint::SharedString{group.title};
    row.directory = slint::SharedString{group.directory};
    row.shortcuts = group.key == "shortcuts" && current_ == tidal::explore_root;
    row.expanded = expanded;
    auto tiles = std::make_shared<slint::VectorModel<ExploreTileRef>>();
    for (auto tile : ordered(group.tiles, preferences_, tile_key)) {
        if (preferences_.is_hidden(tile->path))
            continue;
        ExploreTileRef item{};
        item.path = slint::SharedString{tile->path};
        item.title = slint::SharedString{tile->title};
        item.action = slint::SharedString{tile->action};
        item.icon = slint::SharedString{tile->icon};
        for (const unsigned char c : tile->path)
            item.tone = (item.tone * 31 + c) % 7;
        item.artwork = covers_.get(tile->artwork);
        const auto index = tiles->row_count();
        tiles->push_back(item);
        if (!tile->artwork.empty() && !item.artwork.size().width) {
            covers_.when_ready(tile->artwork, [weak = std::weak_ptr{tiles}, index](slint::Image image) {
                if (auto model = weak.lock()) {
                    auto tile = model->row_data(index).value();
                    tile.artwork = image;
                    model->set_row_data(index, tile);
                }
            });
        }
    }
    row.tiles = std::move(tiles);
    return row;
}

void ExploreController::publish()
{
    auto root = pages_.find(tidal::explore_root);
    if (root == pages_.end())
        return;
    const auto &view = window_->global<ExploreView>();
    std::vector<ExploreGroupRef> groups;
    if (const auto *group = directory(current_)) {
        view.set_title(slint::SharedString{group->title});
        auto row = build_group(*group, true);
        row.title = {};
        if (row.tiles->row_count() > 0)
            groups.push_back(std::move(row));
    } else if (auto page = pages_.find(current_); page != pages_.end()) {
        view.set_title(slint::SharedString{page->second.title});
        for (auto group : ordered(page->second.groups, preferences_, group_key)) {
            if (preferences_.is_hidden(group->key))
                continue;
            auto row = build_group(*group, current_ != tidal::explore_root && group->directory.empty());
            if (row.tiles->row_count() > 0)
                groups.push_back(std::move(row));
        }
        view.set_modules(page->second.modules);
    } else {
        return;
    }
    view.set_groups(std::make_shared<slint::VectorModel<ExploreGroupRef>>(std::move(groups)));
    view.set_editable(!user_.empty() && (current_ == tidal::explore_root || directory(current_)));
    view.set_path(slint::SharedString{current_});
    view.set_loading(false);
    populate_editor();
}

} // namespace slidal
