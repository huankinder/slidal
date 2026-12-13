#include "controllers/app-window-controller.h"

#include "controllers/card_rows.h"
#include "controllers/song_rows.h"
#include "core/tidal/routes.h"

#include <algorithm>

namespace slidal
{

void AppWindowController::open_home_shelf(const std::string &module_id, MusicTab tab)
{
    auto &view = window_->global<HomeView>();
    auto &navigation = window_->global<Navigation>();
    if (shelf_pages_.cards && shelf_pages_.tab == tab && std::string_view{view.get_shelf().module_id} == module_id) {
        navigation.set_page(NavPage::HomeShelf);
        return;
    }

    const auto modules = tab == MusicTab::Explore ? window_->global<ExploreView>().get_modules()
        : tab == MusicTab::Uploads ? window_->global<UploadsView>().get_modules() : view.get_modules();
    for (std::size_t i = 0; modules && i < modules->row_count(); ++i) {
        auto module = modules->row_data(i);
        if (!module || std::string_view{module->module_id} != module_id || !module->cards)
            continue;

        shelf_pages_ = {};
        shelf_pages_.tab = tab;
        shelf_pages_.cards = std::make_shared<slint::VectorModel<MediaCardRef>>();
        shelf_pages_.songs = std::make_shared<slint::VectorModel<Song>>();
        shelf_pages_.track_indices = std::make_shared<slint::VectorModel<int>>();
        shelf_pages_.next_cursor = std::string{module->next_cursor};
        if (tab == MusicTab::Home) {
            if (const auto *section = home_.find(module_id))
                shelf_pages_.native_link = section->link;
        } else if (tab == MusicTab::Explore) {
            shelf_pages_.explore_link = explore_.link_for(module_id);
        }

        // Keep the preview's card model live while its pending artwork arrives.
        for (std::size_t j = 0; j < module->cards->row_count(); ++j) {
            const auto card = module->cards->row_data(j).value();
            shelf_pages_.items.emplace(card.kind, std::string{card.id});
            Song song{};
            if (card.kind == MediaKind::Track && module->rows && j < module->rows->row_count()) {
                song = module->rows->row_data(j)->song;
                song.cover = card.cover;
            }
            index_shelf_item(card.kind, std::move(song));
        }
        attach_song_covers(covers_, shelf_pages_.songs, 0);
        module->tracks = shelf_pages_.songs;
        view.set_shelf(*module);
        view.set_shelf_tab(tab);
        view.set_shelf_track_indices(shelf_pages_.track_indices);
        view.set_shelf_mixed(shelf_pages_.mixed);
        view.set_more_cards(shelf_pages_.cards);
        view.set_shelf_loading(false);
        view.set_shelf_failed(false);
        const auto &explore = shelf_pages_.explore_link;
        view.set_shelf_has_more(!shelf_pages_.next_cursor.empty() || !shelf_pages_.native_link.section.empty()
                                || explore.offset < explore.total);
        navigation.set_page(NavPage::HomeShelf);
        return;
    }
    open_entry({NavEntry::Music, {}, tab}, false);
}

void AppWindowController::index_shelf_item(MediaKind kind, Song song)
{
    if (shelf_pages_.first_kind == MediaKind::None)
        shelf_pages_.first_kind = kind;
    shelf_pages_.mixed |= kind != shelf_pages_.first_kind;
    int index = -1;
    if (kind == MediaKind::Track && song.track.id > 0) {
        index = static_cast<int>(shelf_pages_.songs->row_count());
        song.order = index;
        song.is_favorite = favorites_.is_favorite(tidal::fav_kind::track, std::to_string(song.track.id));
        shelf_pages_.songs->push_back(std::move(song));
    }
    shelf_pages_.track_indices->push_back(index);
}

std::size_t AppWindowController::append_shelf_items(std::vector<tidal::DynamicItem> items)
{
    const auto first_song = shelf_pages_.songs->row_count();
    std::vector<tidal::MediaCard> cards;
    for (auto &item : items) {
        auto &card = item.card;
        if (item.is_track && card.id.empty()) {
            card.kind = tidal::MediaCardKind::track;
            card.id = std::to_string(item.track.id);
            card.title = item.track.title;
            if (!item.track.version.empty())
                card.title += " (" + item.track.version + ")";
            if (!item.track.artists.empty())
                card.subtitle = item.track.artists.front().name;
            card.cover = item.track.cover;
            card.is_explicit = item.track.explicit_rating.value_or(false);
        }
        const auto kind = to_media_kind(card.kind);
        if (card.id.empty() || !shelf_pages_.items.emplace(kind, card.id).second)
            continue;
        Song song{};
        if (item.is_track) {
            song = to_song(item.track);
            // The cover loader coalesces requests for the same URL across layouts.
            song.track.cover_url = slint::SharedString{tidal::cover_url(card.cover, k_card_cover_size)};
        }
        index_shelf_item(kind, std::move(song));
        cards.push_back(std::move(card));
    }

    auto &view = window_->global<HomeView>();
    auto shelf = view.get_shelf();
    if (shelf.title_only && std::ranges::any_of(cards, [](const auto &card) { return !card.subtitle.empty(); })) {
        shelf.title_only = false;
        view.set_shelf(shelf);
    }
    view.set_shelf_mixed(shelf_pages_.mixed);
    append_card_rows(covers_, shelf_pages_.cards, cards);
    attach_song_covers(covers_, shelf_pages_.songs, first_song);
    return cards.size();
}

void AppWindowController::clear_home_shelf()
{
    shelf_pages_ = {};
    auto &view = window_->global<HomeView>();
    view.set_shelf({});
    view.set_shelf_track_indices(std::make_shared<slint::VectorModel<int>>());
    view.set_shelf_mixed(false);
    view.set_more_cards(std::make_shared<slint::VectorModel<MediaCardRef>>());
    view.set_shelf_loading(false);
    view.set_shelf_failed(false);
    view.set_shelf_has_more(false);
}

void AppWindowController::load_home_shelf_page()
{
    auto &view = window_->global<HomeView>();
    if (!shelf_pages_.cards || !view.get_shelf_has_more() || view.get_shelf_loading())
        return;

    view.set_shelf_loading(true);
    view.set_shelf_failed(false);
    const auto current = [this, cards = shelf_pages_.cards] { return shelf_pages_.cards == cards; };
    if (!shelf_pages_.explore_link.path.empty()) {
        const auto &link = shelf_pages_.explore_link;
        auto params = explore_.params();
        params.emplace_back("offset", std::to_string(link.offset));
        params.emplace_back("limit", "30");
        client_.get_json<tidal::HomeItems>(
            {tidal::routes::desktop_base, link.path, "application/json"}, std::move(params),
            [type = link.type](auto root) { return tidal::parse_explore_items(root, type); },
            [this, current](tidal::HomeItems page) {
                if (!current())
                    return;
                const auto added = append_shelf_items(std::move(page.items));
                auto &link = shelf_pages_.explore_link;
                link.offset += page.received;
                const auto &view = window_->global<HomeView>();
                view.set_shelf_has_more(added > 0 && link.offset < link.total);
                view.set_shelf_loading(false);
            },
            [this, current](tidal::Error) {
                if (!current())
                    return;
                const auto &view = window_->global<HomeView>();
                view.set_shelf_failed(true);
                view.set_shelf_loading(false);
            });
        return;
    }
    if (!shelf_pages_.native_link.section.empty()) {
        constexpr std::size_t limit = 30;
        const auto &link = shelf_pages_.native_link;
        auto params = home_.params();
        params.insert(params.end(), link.params.begin(), link.params.end());
        params.emplace_back("offset", std::to_string(shelf_pages_.offset));
        params.emplace_back("limit", std::to_string(limit));
        client_.get_json<tidal::HomeItems>(
            tidal::home_route(link), std::move(params), tidal::parse_home_items,
            [this, current](tidal::HomeItems page) {
                if (!current())
                    return;
                const auto added = append_shelf_items(std::move(page.items));
                const bool more = page.received >= limit && (added > 0 || shelf_pages_.offset == 0);
                shelf_pages_.offset += page.received;
                const auto &view = window_->global<HomeView>();
                view.set_shelf_has_more(more);
                view.set_shelf_loading(false);
            },
            [this, current](tidal::Error) {
                if (!current())
                    return;
                const auto &view = window_->global<HomeView>();
                view.set_shelf_failed(true);
                view.set_shelf_loading(false);
            });
        return;
    }
    auto params = client_.desktop_params();
    const auto seed = view.get_shelf().refresh_seed;
    if (!seed.empty())
        params.emplace_back("refreshSeed", std::string{seed});
    params.emplace_back("include", "items.coverArt,items.thumbnailArt,items.profileArt,items.artists,items.albums.coverArt");
    params.emplace_back("page[cursor]", shelf_pages_.next_cursor);
    client_.get_json<tidal::DynamicItemsPage>(
        tidal::routes::dynamic_module_items(std::string{view.get_shelf().module_id}),
        std::move(params), tidal::parse_dynamic_items_page,
        [this, current](tidal::DynamicItemsPage page) {
            if (!current())
                return;
            append_shelf_items(std::move(page.items));
            auto &view = window_->global<HomeView>();
            shelf_pages_.loaded_cursors.insert(std::move(shelf_pages_.next_cursor));
            shelf_pages_.next_cursor = shelf_pages_.loaded_cursors.contains(page.next_cursor)
                ? std::string{} : std::move(page.next_cursor);
            view.set_shelf_has_more(!shelf_pages_.next_cursor.empty());
            view.set_shelf_loading(false);
        },
        [this, current](tidal::Error) {
            if (!current())
                return;
            auto &view = window_->global<HomeView>();
            view.set_shelf_failed(true);
            view.set_shelf_loading(false);
        });
}

} // namespace slidal
