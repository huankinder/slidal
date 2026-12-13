#include "home_controller.h"

#include "controllers/card_rows.h"
#include "controllers/song_rows.h"

#include <any>
#include <chrono>
#include <format>
#include <random>

namespace slidal
{
namespace
{
std::string time_offset()
{
    using namespace std::chrono;
    try {
        const auto offset = current_zone()->get_info(system_clock::now()).offset;
        const auto minutes_east = duration_cast<minutes>(offset).count();
        const auto total = std::abs(minutes_east);
        return std::format("{}{:02}:{:02}", minutes_east < 0 ? "-" : "+", total / 60, total % 60);
    } catch (const std::runtime_error &) {
        return "+00:00";
    }
}
} // namespace

HomeController::HomeController(tidal::TidalClient &client, CoverLoader &covers, slint::ComponentHandle<AppWindow> window,
                               SettingsStore &settings)
    : client_(client), covers_(covers), window_(std::move(window)), settings_(settings),
      fallback_(client, covers, window_, "HOME_STATIC", NavPage::Music), mixes_(client, covers)
{
    const auto &view = window_->global<HomeView>();
    view.on_load_more([this] { load_more(); });
    view.on_toggle_my_tracks([this] {
        preferences_.toggle("MY_TRACKS_SHORTCUT");
        changed();
    });
    view.on_reset_layout([this] {
        preferences_.reset_layout();
        changed();
    });
    view.on_hide_source([this](const slint::SharedString &id) {
        const auto *shelf = find(id);
        if (!shelf || shelf->source_key.empty() || shelf->source_label.empty())
            return;
        preferences_.hidden_sources[shelf->source_key] = shelf->source_label;
        changed();
    });
    view.on_restore_source([this](const slint::SharedString &key) {
        if (preferences_.hidden_sources.erase(std::string{key}))
            changed();
    });
    view.on_restore_all_sources([this] {
        preferences_.hidden_sources.clear();
        changed();
    });
    view.on_toggle_category([this](const slint::SharedString &key) {
        preferences_.toggle(std::string{key});
        changed();
    });
    view.on_drag_category([](const HomeCategory &item) {
        slint::DataTransfer data;
        if (!item.key.empty())
            data.set_user_data(item);
        return data;
    });
    view.on_accept_category([](const slint::language::DropEvent &event, const slint::SharedString &key) {
        const auto data = event.data.user_data();
        const auto *source = std::any_cast<HomeCategory>(&data);
        using Action = slint::language::DragAction;
        return source && source->key != key ? Action::Move : Action::None;
    });
    view.on_move_category([this](const slint::language::DropEvent &event, const slint::SharedString &key, bool after) {
        const auto data = event.data.user_data();
        if (const auto *source = std::any_cast<HomeCategory>(&data)) {
            preferences_.move(categories_, std::string{source->key}, std::string{key}, after);
            changed();
        }
    });
}

void HomeController::identify(std::string_view user, std::string_view country)
{
    identified_ = true;
    user_ = user;
    country_ = country;
    const auto &layouts = settings_.get().home_layouts;
    const auto found = layouts.find(user_);
    preferences_ = found == layouts.end() ? HomePreferences{} : found->second;
    if (opened_)
        load_more();
}

void HomeController::open()
{
    window_->global<Navigation>().set_page(NavPage::Music);
    if (opened_)
        return;
    opened_ = true;
    window_->global<HomeView>().set_loading(true);
    if (identified_)
        load_more();
}

void HomeController::clear(bool sign_out)
{
    ++generation_;
    opened_ = false;
    fallback_active_ = false;
    fallback_.clear();
    fallback_.set_prefix(nullptr);
    mixes_.clear();
    shelves_.clear();
    seen_.clear();
    cursor_.clear();
    refresh_id_.clear();
    categories_.clear();
    const auto &view = window_->global<HomeView>();
    view.set_categories(std::make_shared<slint::VectorModel<HomeCategory>>());
    view.set_hidden_sources(std::make_shared<slint::VectorModel<HomeCategory>>());
    view.set_customizing(false);
    view.set_personalized(false);
    view.set_has_shortcuts(false);
    view.set_refresh_failed(false);
    view.set_refreshing(false);
    view.set_has_more(false);
    view.set_loading_more(false);
    view.set_load_failed(false);
    if (sign_out) {
        identified_ = false;
        user_.clear();
        country_.clear();
        preferences_ = {};
    }
}

tidal::Params HomeController::params() const
{
    return tidal::home_params(client_.locale(), country_, refresh_id_);
}

const tidal::HomeSection *HomeController::find(std::string_view id) const
{
    for (const auto &shelf : shelves_)
        if (shelf.data.id == id)
            return &shelf.data;
    return nullptr;
}

void HomeController::fallback()
{
    fallback_active_ = true;
    const auto &view = window_->global<HomeView>();
    view.set_loading_more(false);
    view.set_has_more(false);
    fallback_.load();
    mixes_.load([this] { fallback_.set_prefix(mixes_.modules()); });
}

void HomeController::load_more()
{
    const auto &view = window_->global<HomeView>();
    if (fallback_active_) {
        fallback_.load_more();
        return;
    }
    if (!identified_ || view.get_loading_more() || (!shelves_.empty() && cursor_.empty()))
        return;
    if (country_.empty()) {
        fallback();
        return;
    }
    request_page(false);
}

void HomeController::refresh()
{
    const auto &view = window_->global<HomeView>();
    if (view.get_loading_more() || country_.empty())
        return;
    ++generation_;
    view.set_refresh_failed(false);
    view.set_refreshing(true);
    request_page(true);
}

void HomeController::request_page(bool refresh)
{
    const auto &view = window_->global<HomeView>();
    view.set_load_failed(false);
    view.set_loading_more(true);
    const auto refresh_id = refresh ? std::to_string(std::random_device{}() % 1000000000) : refresh_id_;
    auto query = tidal::home_params(client_.locale(), country_, refresh_id);
    query.emplace_back("timeOffset", time_offset());
    if (!refresh && !cursor_.empty())
        query.emplace_back("cursor", cursor_);
    client_.get_json<tidal::HomeFeed>(
        tidal::home_route(), std::move(query), tidal::parse_home_feed,
        [this, generation = generation_, refresh, refresh_id](tidal::HomeFeed page) {
            if (generation != generation_)
                return;
            const auto &view = window_->global<HomeView>();
            if (refresh) {
                view.set_refreshing(false);
                if (page.sections.empty()) {
                    view.set_refresh_failed(true);
                    view.set_loading_more(false);
                    return;
                }
                refresh_id_ = refresh_id;
                shelves_.clear();
                seen_.clear();
                view.set_revision(view.get_revision() + 1);
            }
            for (auto &section : page.sections) {
                if (!find(section.id))
                    shelves_.push_back({std::move(section), std::nullopt});
            }
            cursor_ = seen_.insert(page.cursor).second ? std::move(page.cursor) : std::string{};
            if (shelves_.empty() && cursor_.empty()) {
                fallback();
                return;
            }
            publish();
            view.set_has_more(!cursor_.empty());
            view.set_loading_more(false);
        },
        [this, generation = generation_, refresh](tidal::Error) {
            if (generation != generation_)
                return;
            const auto &view = window_->global<HomeView>();
            if (refresh) {
                view.set_refreshing(false);
                view.set_refresh_failed(true);
                view.set_loading_more(false);
                return;
            }
            if (shelves_.empty()) {
                fallback();
                return;
            }
            view.set_load_failed(true);
            view.set_loading_more(false);
        });
}

void HomeController::changed()
{
    settings_.set_home_preferences(user_, preferences_);
    publish();
}

void HomeController::publish()
{
    std::vector<Shelf *> ordered;
    for (auto &shelf : shelves_)
        ordered.push_back(&shelf);
    if (!preferences_.order.empty()) {
        std::stable_sort(ordered.begin(), ordered.end(), [this](const Shelf *a, const Shelf *b) {
            return preferences_.rank(a->data.category) < preferences_.rank(b->data.category);
        });
    }

    categories_.clear();
    std::vector<HomeCategory> categories;
    std::vector<HomeModuleRef> rows;
    for (auto *shelf : ordered) {
        const auto &key = shelf->data.category;
        const bool hidden = preferences_.is_hidden(key);
        if (std::find(categories_.begin(), categories_.end(), key) == categories_.end()) {
            categories_.push_back(key);
            categories.push_back({slint::SharedString{key}, slint::SharedString{shelf->data.title}, hidden});
        }
        if (!preferences_.shows(key, shelf->data.source_key))
            continue;
        if (shelf->data.shortcuts && shelf->data.items.empty() && preferences_.is_hidden("MY_TRACKS_SHORTCUT"))
            continue;
        if (!shelf->row)
            shelf->row = build_feed_row(covers_, shelf->data);
        rows.push_back(*shelf->row);
    }
    const auto &view = window_->global<HomeView>();
    std::vector<HomeCategory> hidden_sources;
    for (const auto &[key, label] : preferences_.hidden_sources)
        hidden_sources.push_back({slint::SharedString{key}, slint::SharedString{label}, true});
    view.set_hidden_sources(std::make_shared<slint::VectorModel<HomeCategory>>(std::move(hidden_sources)));
    view.set_has_shortcuts(std::ranges::any_of(shelves_, [](const Shelf &shelf) { return shelf.data.shortcuts; }));
    view.set_show_my_tracks(!preferences_.is_hidden("MY_TRACKS_SHORTCUT"));
    view.set_personalized(!categories.empty() && !user_.empty());
    view.set_categories(std::make_shared<slint::VectorModel<HomeCategory>>(std::move(categories)));
    view.set_custom_order(!preferences_.order.empty());
    view.set_modules(std::make_shared<slint::VectorModel<HomeModuleRef>>(std::move(rows)));
    view.set_loading(false);
    view.set_error({});
}

HomeModuleRef build_feed_row(CoverLoader &covers, const tidal::HomeSection &section)
{
    HomeModuleRef row{};
    row.module_id = slint::SharedString{section.id};
    row.category = slint::SharedString{section.category};
    row.source_label = slint::SharedString{section.source_label};
    row.shortcuts = section.shortcuts;
    if (section.source) {
        row.source_prefix = slint::SharedString{section.source_prefix};
        row.source = build_card_model(covers, std::span{&section.source->card, 1});
    }
    row.title = slint::SharedString{section.title};
    row.native_view_all = !section.link.section.empty();
    row.compact = section.compact;
    const bool list = section.compact || std::any_of(section.items.begin(), section.items.end(),
        [](const auto &item) { return item.is_track; });
    row.layout = list ? ModuleLayout::List : ModuleLayout::Grid;
    auto cards = std::make_shared<slint::VectorModel<MediaCardRef>>();
    auto entries = std::make_shared<slint::VectorModel<HomeRowRef>>();
    auto songs = std::make_shared<slint::VectorModel<Song>>();
    row.title_only = true;
    for (const auto &item : section.items) {
        auto card = to_card_ref(item.card);
        const auto url = tidal::cover_url(item.card.cover, k_card_cover_size);
        card.cover = covers.get(url);
        const auto index = cards->row_count();
        cards->push_back(card);
        if (!card.subtitle.empty())
            row.title_only = false;
        if (list) {
            HomeRowRef entry{};
            entry.id = card.id;
            entry.title = card.title;
            entry.subtitle = card.subtitle;
            entry.kind = card.kind;
            entry.cover = card.cover;
            if (item.is_track) {
                entry.duration = item.track.duration;
                entry.track_index = static_cast<int>(songs->row_count());
                entry.song = to_song(item.track);
                entry.song.cover = card.cover;
                songs->push_back(entry.song);
            }
            entries->push_back(entry);
        }
        if (url.empty() || card.cover.size().width)
            continue;
        covers.when_ready(url, [index, cards = std::weak_ptr{cards}, entries = std::weak_ptr{entries},
                                 songs = std::weak_ptr{songs}](slint::Image image) {
            if (auto model = cards.lock()) {
                auto card = model->row_data(index).value();
                card.cover = image;
                model->set_row_data(index, card);
            }
            if (auto model = entries.lock(); model && index < model->row_count()) {
                auto entry = model->row_data(index).value();
                entry.cover = image;
                if (entry.kind == MediaKind::Track) {
                    entry.song.cover = image;
                    if (auto tracks = songs.lock())
                        tracks->set_row_data(entry.track_index, entry.song);
                }
                model->set_row_data(index, entry);
            }
        });
    }
    row.cards = cards;
    row.rows = entries;
    row.tracks = songs;
    return row;
}
} // namespace slidal
