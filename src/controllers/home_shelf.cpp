#include "controllers/app-window-controller.h"

#include "controllers/card_rows.h"
#include "core/tidal/routes.h"

#include <algorithm>

namespace slidal
{

void AppWindowController::open_home_shelf(const std::string &module_id)
{
    auto &view = window_->global<HomeView>();
    auto &navigation = window_->global<Navigation>();
    if (shelf_pages_.cards && std::string_view{view.get_shelf().module_id} == module_id) {
        navigation.set_page(NavPage::HomeShelf);
        return;
    }

    const auto modules = view.get_modules();
    for (std::size_t i = 0; modules && i < modules->row_count(); ++i) {
        const auto module = modules->row_data(i);
        if (!module || std::string_view{module->module_id} != module_id || !module->cards)
            continue;

        shelf_pages_ = {};
        shelf_pages_.cards = std::make_shared<slint::VectorModel<MediaCardRef>>();
        shelf_pages_.next_cursor = std::string{module->next_cursor};
        if (const auto *section = home_.find(module_id)) {
            shelf_pages_.native_link = section->link;
            for (const auto &item : section->items)
                if (item.is_track)
                    shelf_pages_.tracks.emplace(item.card.id, item.track);
        }
        for (std::size_t j = 0; j < module->cards->row_count(); ++j) {
            const auto card = module->cards->row_data(j).value();
            shelf_pages_.items.emplace(card.kind, std::string{card.id});
        }
        view.set_shelf(*module);
        view.set_more_cards(shelf_pages_.cards);
        view.set_shelf_loading(false);
        view.set_shelf_failed(false);
        view.set_shelf_has_more(!shelf_pages_.next_cursor.empty() || !shelf_pages_.native_link.section.empty());
        navigation.set_page(NavPage::HomeShelf);
        return;
    }
    home_.open();
}

void AppWindowController::clear_home_shelf()
{
    shelf_pages_ = {};
    auto &view = window_->global<HomeView>();
    view.set_shelf({});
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
                std::vector<tidal::MediaCard> cards;
                for (auto &item : page.items) {
                    if (!shelf_pages_.items.emplace(to_media_kind(item.card.kind), item.card.id).second)
                        continue;
                    if (item.is_track)
                        shelf_pages_.tracks.emplace(item.card.id, std::move(item.track));
                    cards.push_back(std::move(item.card));
                }
                append_card_rows(covers_, shelf_pages_.cards, cards, current);
                const bool more = page.received >= limit && (!cards.empty() || shelf_pages_.offset == 0);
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
    params.emplace_back("include", "items.coverArt,items.thumbnailArt,items.profileArt,items.artists,items.albums.coverArt");
    params.emplace_back("page[cursor]", shelf_pages_.next_cursor);
    client_.get_json<tidal::DynamicItemsPage>(
        tidal::routes::dynamic_module_items(std::string{view.get_shelf().module_id}),
        std::move(params), tidal::parse_dynamic_items_page,
        [this, current](tidal::DynamicItemsPage page) {
            if (!current())
                return;
            std::vector<tidal::MediaCard> cards;
            for (auto &item : page.items) {
                auto &card = item.card;
                if (item.is_track) {
                    card.kind = tidal::MediaCardKind::track;
                    card.id = std::to_string(item.track.id);
                    card.title = item.track.title;
                    if (!item.track.version.empty())
                        card.title += " (" + item.track.version + ")";
                    if (!item.track.artists.empty())
                        card.subtitle = item.track.artists.front().name;
                    card.cover = item.track.cover;
                    shelf_pages_.tracks.emplace(card.id, std::move(item.track));
                }
                if (shelf_pages_.items.emplace(to_media_kind(card.kind), card.id).second)
                    cards.push_back(std::move(card));
            }
            auto &view = window_->global<HomeView>();
            auto shelf = view.get_shelf();
            if (shelf.title_only && std::any_of(cards.begin(), cards.end(),
                    [](const tidal::MediaCard &card) { return !card.subtitle.empty(); })) {
                shelf.title_only = false;
                view.set_shelf(shelf);
            }
            append_card_rows(covers_, shelf_pages_.cards, cards, current);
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
