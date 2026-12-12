#include "artist_controller.h"

#include "controllers/ui_error.h"

#include "controllers/card_rows.h"
#include "controllers/song_rows.h"
#include "core/tidal/credits.h"
#include "core/tidal/routes.h"

#include <algorithm>
#include <cstddef>
#include <memory>
#include <utility>

namespace slidal
{

namespace
{

constexpr int k_artist_cover_size = 480;
constexpr std::size_t k_top_tracks_cap = 10;
constexpr std::size_t k_cache_size = 8;
constexpr std::size_t k_grid_batch = 28;
constexpr auto k_page_delay = std::chrono::milliseconds(400);
constexpr std::size_t k_biography_limit = 1024;

std::string shortened_biography(std::string_view text, bool &expandable)
{
    expandable = text.size() > k_biography_limit;
    if (!expandable)
        return std::string{text};

    std::size_t cut = k_biography_limit;
    while (cut > 0 && (static_cast<unsigned char>(text[cut]) & 0xC0) == 0x80)
        --cut;

    std::string preview{text.substr(0, cut)};
    while (!preview.empty() &&
           (preview.back() == ' ' || preview.back() == '\n' || preview.back() == '\r'))
        preview.pop_back();
    return preview + "...";
}

} // namespace

bool ArtistController::Shelf::sortable() const
{
    return !cards.empty() && cards.front().kind == tidal::MediaCardKind::album;
}

void ArtistController::Shelf::append(std::vector<tidal::DynamicItem> items)
{
    for (auto &item : items) {
        if (credits && item.is_track && seen.insert(std::to_string(item.track.id)).second)
            tracks.push_back(std::move(item.track));
        else if (!credits && !item.is_track && seen.insert(item.card.id).second)
            cards.push_back(std::move(item.card));
    }
}

ArtistController::ArtistController(tidal::TidalClient &client, tidal::FavoritesService &favorites,
                                   CoverLoader &covers, slint::ComponentHandle<AppWindow> window,
                                   SettingsStore &settings, std::shared_ptr<const TextCollator> collator)
    : client_(client), favorites_(favorites), covers_(covers), window_(std::move(window)),
      settings_(settings), collator_(std::move(collator))
{
    auto &view = window_->global<ArtistView>();
    view.on_sort_releases([this](const slint::SharedString &id, int order) {
        if (!current_ || order < 0 || order > 3)
            return;
        for (std::size_t i = 0; i < current_->shelves.size(); ++i) {
            auto &shelf = current_->shelves[i];
            if (shelf.id != std::string_view{id} || !shelf.sortable())
                continue;
            settings_.set_release_sort(shelf.title, order);
            sort_releases(shelf);
            publish_shelf(i);
            schedule_page();
            break;
        }
    });
    view.on_more_items([this](const slint::SharedString &id) {
        if (!current_)
            return;
        for (std::size_t i = 0; i < current_->shelves.size(); ++i) {
            auto &shelf = current_->shelves[i];
            if (shelf.id != std::string_view{id})
                continue;
            shelf.failed = false;
            shelf.visible += 14;
            publish_shelf(i);
            schedule_page();
            break;
        }
    });
    view.on_retry_sections([this] {
        if (current_)
            load_discography();
    });
    auto &collection = window_->global<ArtistTopTracksView>();
    collection.on_load_more([this] { load_more(); });
    collection.on_filter_role([this](const slint::SharedString &role) {
        if (!current_ || (!role.empty() && !current_->roles.contains(std::string{role})))
            return;
        auto &view = window_->global<ArtistTopTracksView>();
        view.set_active_role(role);
        view.set_songs(std::make_shared<slint::VectorModel<Song>>());
        show_collection();
    });
}

void ArtistController::open(std::string_view artist_id)
{
    auto &view = window_->global<ArtistView>();
    window_->global<Navigation>().set_page(NavPage::Artist);
    if (current_ && current_->id == artist_id && view.get_error().empty()) {
        schedule_page();
        return;
    }

    if (current_)
        current_->scroll = view.get_scroll_position();
    page_timer_.stop();
    fetching_ = false;
    loading_tracks_ = false;
    roles_failed_ = false;
    next_shelf_ = 0;
    const auto generation = ++generation_;
    auto cached = std::find_if(cache_.begin(), cache_.end(),
                               [artist_id](const auto &data) { return data->id == artist_id; });
    if (cached != cache_.end()) {
        current_ = *cached;
        cache_.erase(cached);
    } else {
        current_ = std::make_shared<ArtistData>();
        current_->id = artist_id;
    }
    cache_.push_front(current_);
    if (cache_.size() > k_cache_size)
        cache_.pop_back();

    window_->global<ArtistTopTracksView>().invoke_clear();
    view.invoke_clear();
    rows_ = std::make_shared<slint::VectorModel<DiscographyShelfRef>>();
    view.set_discography(rows_);
    view.set_artist_id(slint::SharedString{artist_id});
    view.set_loading(true);
    view.set_is_following(favorites_.is_favorite(tidal::fav_kind::artist, current_->id));
    view.set_share_url(slint::SharedString{"https://listen.tidal.com/artist/" + current_->id});
    if (!current_->detail.artist.name.empty()) {
        apply_detail();
        return;
    }

    client_.get_json<std::string>(
        tidal::routes::artist_radio(current_->id), {}, tidal::parse_radio_playlist_id,
        [this, generation](std::string mix_id) {
            if (generation != generation_)
                return;
            current_->has_radio = !mix_id.empty();
            window_->global<ArtistView>().set_has_radio(current_->has_radio);
        },
        [](tidal::Error) {});

    client_.get_json<tidal::ArtistDetail>(
        tidal::routes::artist(artist_id), {{"include", "biography,profileArt"}}, tidal::parse_artist_detail,
        [this, generation](tidal::ArtistDetail detail) {
            if (generation != generation_)
                return;
            current_->detail = std::move(detail);
            apply_detail();
        },
        [this, generation](tidal::Error error) {
            if (generation != generation_)
                return;
            auto &view = window_->global<ArtistView>();
            view.set_loading(false);
            view.set_error(ui_error(window_, error.message,
                         window_->global<UiMessages>().invoke_could_not_load_artist()));
        });
}

void ArtistController::clear()
{
    ++generation_;
    page_timer_.stop();
    current_.reset();
    rows_.reset();
    cache_.clear();
    window_->global<ArtistView>().invoke_clear();
    window_->global<ArtistTopTracksView>().invoke_clear();
}

void ArtistController::apply_detail()
{
    const auto generation = generation_;
    const auto &detail = current_->detail;
    auto &view = window_->global<ArtistView>();
    view.set_has_radio(current_->has_radio);
    view.set_name(slint::SharedString{detail.artist.name});
    view.set_fan_count(detail.artist.number_of_followers);

    bool biography_expandable = false;
    const std::string preview = shortened_biography(detail.biography_preview, biography_expandable);
    if (auto styled = slint::StyledText::from_markdown(detail.biography))
        view.set_biography(std::move(*styled));
    else
        view.set_biography(slint::StyledText::from_plain_text(detail.biography));
    view.set_biography_short(slint::SharedString{preview});
    view.set_biography_expandable(biography_expandable);

    const std::string url = tidal::cover_url(detail.artist.cover, k_artist_cover_size);
    view.set_portrait(covers_.get(url));
    if (!url.empty() && covers_.get(url).size().width == 0) {
        covers_.when_ready(url,
                           [this, generation](slint::Image image) {
                               if (generation == generation_)
                                   window_->global<ArtistView>().set_portrait(std::move(image));
                           });
    }

    view.set_loading(false);
    view.set_error(slint::SharedString{});

    if (current_->top_loaded)
        publish_tracks();
    else
        load_top_tracks();
    for (std::size_t index = 0; index < current_->shelves.size(); ++index) {
        sort_releases(current_->shelves[index]);
        publish_shelf(index);
    }
    view.set_scroll_position(current_->scroll);
    if (!current_->sections_complete)
        load_discography();
    else
        schedule_page();
}

void ArtistController::open_collection(std::string_view artist_id, std::string_view module_id)
{
    if (!current_ || current_->id != artist_id)
        open(artist_id);
    auto &view = window_->global<ArtistTopTracksView>();
    window_->global<Navigation>().set_page(NavPage::ArtistTopTracks);
    if (std::string_view{view.get_artist_id()} != artist_id || std::string_view{view.get_module_id()} != module_id) {
        view.invoke_clear();
        view.set_artist_id(slint::SharedString{artist_id});
        view.set_module_id(slint::SharedString{module_id});
        grid_limit_ = k_grid_batch;
        show_collection();
    }
    schedule_page();
}

void ArtistController::load_top_tracks()
{
    if (loading_tracks_)
        return;
    loading_tracks_ = true;
    tidal::Params params = {
        {"collapseBy", "FINGERPRINT"},
        {"include", "tracks,tracks.artists,tracks.albums,tracks.albums.coverArt"},
    };
    if (!current_->top_cursor.empty())
        params.emplace_back("page[cursor]", current_->top_cursor);
    client_.get_json<tidal::PlaylistItemsPage>(
        tidal::routes::artist_tracks(current_->id), std::move(params), tidal::parse_playlist_items,
        [this, generation = generation_](tidal::PlaylistItemsPage page) {
            if (generation != generation_)
                return;
            loading_tracks_ = false;
            auto &data = *current_;
            if (page.tracks.empty() || !data.top_cursors.insert(page.next_cursor).second)
                page.next_cursor.clear();
            data.top_cursor = std::move(page.next_cursor);
            data.top_loaded = true;
            for (auto &track : page.tracks)
                data.top.push_back(std::move(track));
            publish_tracks();
        },
        [this, generation = generation_](tidal::Error error) {
            if (generation != generation_)
                return;
            loading_tracks_ = false;
            auto &view = window_->global<ArtistTopTracksView>();
            if (!view.get_artist_id().empty() && view.get_module_id().empty()) {
                view.set_loading(false);
                view.set_error(ui_error(window_, error.message,
                    window_->global<UiMessages>().invoke_could_not_load_top_tracks()));
            }
        });
}

void ArtistController::publish_tracks()
{
    const auto &tracks = current_->top;
    auto &view = window_->global<ArtistView>();
    if (!view.get_top_tracks() || view.get_top_tracks()->row_count() < std::min(k_top_tracks_cap, tracks.size()))
        view.set_top_tracks(build_songs(std::span{tracks}.first(std::min(k_top_tracks_cap, tracks.size())), true));

    auto &full = window_->global<ArtistTopTracksView>();
    if (full.get_module_id().empty() && !full.get_artist_id().empty())
        show_collection();
}

void ArtistController::load_discography()
{
    auto &view = window_->global<ArtistView>();
    view.set_sections_failed(false);
    if (!current_->page_id.empty()) {
        load_sections();
        return;
    }
    tidal::Params params = client_.desktop_params();
    params.emplace_back("filter[pageType]", "ARTIST");
    params.emplace_back("filter[subject]", "artists:" + current_->id);
    params.emplace_back("include", "modules");
    client_.get_json<tidal::DynamicPage>(
        tidal::routes::dynamic_pages(), std::move(params), tidal::parse_dynamic_page,
        [this, generation = generation_](tidal::DynamicPage page) {
            if (generation != generation_)
                return;
            current_->page_id = std::move(page.id);
            load_sections();
        },
        [this, generation = generation_](tidal::Error) {
            if (generation == generation_)
                window_->global<ArtistView>().set_sections_failed(true);
        });
}

void ArtistController::load_sections()
{
    tidal::Params params = client_.desktop_params();
    params.emplace_back("include",
        "modules.items,modules.items.coverArt,modules.items.thumbnailArt,"
        "modules.items.profileArt,modules.items.artists");
    if (!current_->sections_cursor.empty())
        params.emplace_back("page[cursor]", current_->sections_cursor);

    client_.get_json<tidal::DynamicModulesPage>(
        tidal::routes::dynamic_page_modules(current_->page_id), std::move(params),
        tidal::parse_dynamic_modules_page,
        [this, generation = generation_](tidal::DynamicModulesPage page) {
            if (generation != generation_)
                return;
            auto &data = *current_;
            for (auto &module : page.modules) {
                if (module.items.empty() || module.id.empty() || module.title.empty())
                    continue;
                if (std::any_of(data.shelves.begin(), data.shelves.end(),
                               [&](const Shelf &shelf) { return shelf.id == module.id; }))
                    continue;
                Shelf shelf;
                shelf.id = module.id;
                shelf.title = module.title;
                shelf.cursor = module.items_next_cursor;
                if (module.items.front().is_track) {
                    const auto title = slint::SharedString{shelf.title}.to_lowercase();
                    if (std::string_view{title}.find("credit") == std::string_view::npos
                        && std::string_view{title}.find("crédit") == std::string_view::npos)
                        continue;
                    shelf.credits = true;
                }
                shelf.append(std::move(module.items));
                sort_releases(shelf);
                data.shelves.push_back(std::move(shelf));
                publish_shelf(data.shelves.size() - 1);
            }
            data.sections_cursor = std::move(page.next_cursor);
            data.sections_complete = data.sections_cursor.empty()
                || !data.sections_seen.insert(data.sections_cursor).second;
            if (!data.sections_complete)
                load_sections();
            else
                schedule_page();
        },
        [this, generation = generation_](tidal::Error) {
            if (generation == generation_)
                window_->global<ArtistView>().set_sections_failed(true);
        });
}

int ArtistController::order_for(const Shelf &shelf) const
{
    const auto &orders = settings_.get().release_sorts;
    const auto found = orders.find(shelf.title);
    return found == orders.end() ? 0 : found->second;
}

void ArtistController::sort_releases(Shelf &shelf)
{
    if (!shelf.sortable() || !shelf.cursor.empty())
        return;

    const int order = order_for(shelf);
    std::stable_sort(shelf.cards.begin(), shelf.cards.end(), [this, order](const auto &a, const auto &b) {
        if (order >= 2) {
            const int result = collator_->compare(a.title, b.title);
            return order == 2 ? result < 0 : result > 0;
        }
        if (a.release_date.empty() != b.release_date.empty())
            return b.release_date.empty();
        return order == 0 ? a.release_date > b.release_date : a.release_date < b.release_date;
    });
}

void ArtistController::schedule_page()
{
    if (!current_ || fetching_ || page_timer_.running())
        return;

    page_timer_.start(slint::TimerMode::SingleShot, k_page_delay, [this] {
        const auto page = window_->global<Navigation>().get_page();
        if (page != NavPage::Artist && page != NavPage::ArtistTopTracks)
            return;
        const auto &view = window_->global<ArtistTopTracksView>();
        const auto module = view.get_module_id();
        const auto &shelves = current_->shelves;
        for (std::size_t i = 0; i < shelves.size(); ++i) {
            if (shelves[i].credits && !shelves[i].preview_loaded && !shelves[i].failed) {
                fetch_page(i);
                return;
            }
        }
        if (page == NavPage::ArtistTopTracks && !module.empty()) {
            for (std::size_t i = 0; i < shelves.size(); ++i) {
                const auto &shelf = shelves[i];
                if (shelf.id != std::string_view{module} || shelf.failed)
                    continue;
                if (shelf.credits && !roles_failed_ && current_->credited < shelf.tracks.size()) {
                    load_roles(shelf);
                    return;
                }
                if (!shelf.cursor.empty() && (shelf.sortable()
                    || grid_limit_ > shelf.cards.size() + shelf.tracks.size())) {
                    fetch_page(i);
                    return;
                }
            }
        }
        for (std::size_t n = 0; n < shelves.size(); ++n) {
            const auto i = (next_shelf_ + n) % shelves.size();
            const auto &shelf = shelves[i];
            if (shelf.failed || shelf.cursor.empty() || shelf.credits)
                continue;
            if (shelf.sortable() || shelf.cards.size() < shelf.visible) {
                next_shelf_ = i + 1;
                fetch_page(i);
                return;
            }
        }
    });
}

void ArtistController::fetch_page(std::size_t index)
{
    fetching_ = true;
    const auto &shelf = current_->shelves[index];
    tidal::Params params = client_.desktop_params();
    params.emplace_back("include", shelf.credits ? "items.artists,items.albums.coverArt"
        : "items.coverArt,items.thumbnailArt,items.profileArt,items.artists");
    const bool preview = shelf.credits && !shelf.preview_loaded;
    if (!preview)
        params.emplace_back("page[cursor]", shelf.cursor);

    client_.get_json<tidal::DynamicItemsPage>(
        tidal::routes::dynamic_module_items(shelf.id), std::move(params), tidal::parse_dynamic_items_page,
        [this, generation = generation_, index, preview](tidal::DynamicItemsPage page) {
            if (generation != generation_)
                return;
            fetching_ = false;
            auto &shelf = current_->shelves[index];
            if (preview) {
                shelf.preview_loaded = true;
                if (std::any_of(page.items.begin(), page.items.end(), [](const auto &item) { return item.is_track; })) {
                    shelf.seen.clear();
                    shelf.tracks.clear();
                    shelf.append(std::move(page.items));
                    shelf.cursor = std::move(page.next_cursor);
                    auto &full = window_->global<ArtistTopTracksView>();
                    if (std::string_view{full.get_module_id()} == shelf.id)
                        full.set_songs(std::make_shared<slint::VectorModel<Song>>());
                }
                publish_shelf(index);
                schedule_page();
                return;
            }
            shelf.cursors.insert(shelf.cursor);
            const auto before = shelf.seen.size();
            shelf.append(std::move(page.items));
            shelf.cursor = std::move(page.next_cursor);
            if (shelf.cursors.contains(shelf.cursor))
                shelf.cursor.clear();
            sort_releases(shelf);
            if (shelf.cursor.empty() || before <= shelf.visible || !shelf.sortable())
                publish_shelf(index);
            else if (std::string_view{window_->global<ArtistTopTracksView>().get_module_id()} == shelf.id
                     && before < grid_limit_)
                show_collection();
            schedule_page();
        },
        [this, generation = generation_, index](tidal::Error error) {
            if (generation != generation_)
                return;
            fetching_ = false;
            auto &shelves = current_->shelves;
            for (std::size_t i = 0; i < shelves.size(); ++i) {
                if (i == index || (error.status == 429 && !shelves[i].cursor.empty())) {
                    shelves[i].failed = true;
                    publish_shelf(i);
                }
            }
            if (error.status != 429)
                schedule_page();
        });
}

void ArtistController::publish_shelf(std::size_t index)
{
    auto &shelf = current_->shelves[index];
    DiscographyShelfRef row{};
    row.module_id = slint::SharedString{shelf.id};
    row.title = slint::SharedString{shelf.title};
    row.sortable = shelf.sortable();
    row.order = order_for(shelf);
    row.sorting = row.sortable && !shelf.cursor.empty() && !shelf.failed;
    row.more = shelf.cards.size() > shelf.visible
        || (!shelf.cursor.empty() && shelf.cards.size() == shelf.visible);
    row.failed = shelf.failed;
    row.credits = shelf.credits;
    row.video = !shelf.cards.empty() && shelf.cards.front().kind == tidal::MediaCardKind::video;
    if (shelf.credits) {
        window_->global<ArtistView>().set_credits_id(row.module_id);
        row.tracks = build_songs(std::span{shelf.tracks}.first(std::min<std::size_t>(4, shelf.tracks.size())), true);
    } else {
        row.items = build_cards(shelf, shelf.visible);
    }
    if (index == rows_->row_count())
        rows_->push_back(row);
    else
        rows_->set_row_data(index, row);

    auto &view = window_->global<ArtistTopTracksView>();
    if (view.get_module_id() == row.module_id)
        show_collection();
}

void ArtistController::append_tracks(std::span<const tidal::Track> tracks)
{
    auto &view = window_->global<ArtistTopTracksView>();
    auto model = song_vector_model(view.get_songs());
    if (!model) {
        view.set_songs(build_songs(tracks));
        return;
    }
    const auto first = model->row_count();
    for (std::size_t i = first; i < tracks.size(); ++i) {
        const auto &track = tracks[i];
        model->push_back(to_song(track, favorites_.is_favorite(tidal::fav_kind::track,
                                                              std::to_string(track.id))));
    }
    attach_song_covers(covers_, model, first);
}

void ArtistController::show_collection()
{
    auto &view = window_->global<ArtistTopTracksView>();
    view.set_artist_name(window_->global<ArtistView>().get_name());
    view.set_error(slint::SharedString{});
    const auto id = view.get_module_id();
    if (id.empty()) {
        append_tracks(current_->top);
        view.set_more(!current_->top_cursor.empty());
        view.set_loading(!current_->top_loaded);
        return;
    }

    for (std::size_t i = 0; i < current_->shelves.size(); ++i) {
        const auto &shelf = current_->shelves[i];
        if (shelf.id != std::string_view{id})
            continue;
        auto row = rows_->row_data(i).value();
        if (shelf.credits) {
            std::vector<slint::SharedString> names;
            for (const auto &[role, ids] : current_->roles)
                names.emplace_back(role);
            view.set_roles(std::make_shared<slint::VectorModel<slint::SharedString>>(std::move(names)));
            const std::string role{view.get_active_role()};
            if (role.empty()) {
                append_tracks(shelf.tracks);
            } else {
                std::vector<tidal::Track> matching;
                const auto &ids = current_->roles.at(role);
                for (const auto &track : shelf.tracks)
                    if (ids.contains(std::to_string(track.id)))
                        matching.push_back(track);
                append_tracks(matching);
            }
        } else {
            row.items = build_cards(shelf, grid_limit_);
        }
        view.set_shelf(row);
        view.set_more(!shelf.failed && (!shelf.cursor.empty() || grid_limit_ < shelf.cards.size()));
        view.set_loading(false);
        return;
    }
    view.set_loading(!current_->sections_complete);
}

void ArtistController::load_more()
{
    if (!current_)
        return;
    auto &view = window_->global<ArtistTopTracksView>();
    const auto module = view.get_module_id();
    if (module.empty()) {
        if (!current_->top_cursor.empty() || !current_->top_loaded) {
            view.set_more(false);
            view.set_error({});
            load_top_tracks();
        }
        return;
    }

    for (std::size_t i = 0; i < current_->shelves.size(); ++i) {
        auto &shelf = current_->shelves[i];
        if (shelf.id != std::string_view{module})
            continue;
        if (shelf.failed) {
            shelf.failed = false;
            publish_shelf(i);
        }
        if (grid_limit_ < shelf.cards.size()) {
            grid_limit_ += k_grid_batch;
            show_collection();
        } else {
            grid_limit_ = std::max(grid_limit_, shelf.cards.size() + shelf.tracks.size() + 1);
            view.set_more(false);
        }
        schedule_page();
        return;
    }
}

void ArtistController::load_roles(const Shelf &shelf)
{
    const auto end = std::min(current_->credited + 20, shelf.tracks.size());
    std::string ids;
    for (auto i = current_->credited; i < end; ++i) {
        if (!ids.empty())
            ids += ',';
        ids += std::to_string(shelf.tracks[i].id);
    }

    fetching_ = true;
    client_.get_json<tidal::CreditsPage>(
        tidal::routes::tracks(), {{"filter[id]", ids}, {"include", "credits.artist"}},
        tidal::parse_album_credits,
        [this, generation = generation_, end](tidal::CreditsPage page) {
            if (generation != generation_)
                return;
            fetching_ = false;
            current_->credited = end;
            for (const auto &track : page.tracks)
                for (const auto &credit : track.credits)
                    if (!credit.role.empty() && credit.artist_id == current_->id)
                        current_->roles[credit.role].insert(track.id);
            if (window_->global<ArtistTopTracksView>().get_shelf().credits)
                show_collection();
            schedule_page();
        },
        [this, generation = generation_](tidal::Error error) {
            if (generation != generation_)
                return;
            fetching_ = false;
            roles_failed_ = true;
            if (error.status != 429)
                schedule_page();
        });
}

std::shared_ptr<slint::VectorModel<MediaCardRef>>
ArtistController::build_cards(const Shelf &shelf, std::size_t count)
{
    const auto cards = std::span{shelf.cards}.first(std::min(count, shelf.cards.size()));
    auto model = build_card_model(covers_, cards, [this, generation = generation_] {
        return generation == generation_;
    });
    if (!shelf.sortable())
        return model;

    for (std::size_t i = 0; i < cards.size(); ++i) {
        const auto &card = cards[i];
        auto row = model->row_data(i).value();
        std::string info = card.release_date.substr(0, 4);
        std::string type = card.album_type;
        if (type == "ALBUM")
            type = "Album";
        else if (type == "SINGLE")
            type = "Single";
        if (!type.empty()) {
            if (!info.empty())
                info += " · ";
            info += type;
        }
        row.release_info = slint::SharedString{info};
        std::vector<ArtistRef> others;
        for (const auto &artist : card.release_artists)
            if (std::to_string(artist.id) != current_->id)
                others.push_back(to_artist_ref(artist));
        row.collaborators = std::make_shared<slint::VectorModel<ArtistRef>>(std::move(others));
        model->set_row_data(i, row);
    }
    return model;
}

std::shared_ptr<slint::VectorModel<Song>>
ArtistController::build_songs(std::span<const tidal::Track> tracks, bool guests)
{
    std::vector<Song> songs;
    songs.reserve(tracks.size());
    for (const auto &track : tracks) {
        auto song = to_song(track, favorites_.is_favorite(tidal::fav_kind::track, std::to_string(track.id)));
        if (guests) {
            std::vector<ArtistRef> artists;
            for (const auto &artist : track.artists)
                if (std::to_string(artist.id) != current_->id)
                    artists.push_back(to_artist_ref(artist));
            song.credit_artists = std::make_shared<slint::VectorModel<ArtistRef>>(std::move(artists));
        }
        songs.push_back(std::move(song));
    }
    auto model = std::make_shared<slint::VectorModel<Song>>(std::move(songs));
    attach_song_covers(covers_, model, 0);
    return model;
}

void ArtistController::set_track_favorite(int track_id, bool favorite)
{
    if (rows_)
        for (std::size_t i = 0; i < rows_->row_count(); ++i)
            if (auto model = song_vector_model(rows_->row_data(i)->tracks))
                apply_track_favorite(*model, track_id, favorite);
    if (auto model = song_vector_model(window_->global<ArtistView>().get_top_tracks()))
        apply_track_favorite(*model, track_id, favorite);
    if (auto model = song_vector_model(window_->global<ArtistTopTracksView>().get_songs()))
        apply_track_favorite(*model, track_id, favorite);
}

void ArtistController::set_following(const std::string &artist_id, bool following)
{
    auto &view = window_->global<ArtistView>();
    if (std::string{view.get_artist_id()} == artist_id)
        view.set_is_following(following);
}

void ArtistController::refresh_favorites(tidal::fav_kind kind)
{
    auto &view = window_->global<ArtistView>();
    if (kind == tidal::fav_kind::artist) {
        const auto artist_id = view.get_artist_id();
        if (!artist_id.empty())
            view.set_is_following(favorites_.is_favorite(kind, artist_id));
        return;
    }
    if (rows_)
        for (std::size_t i = 0; i < rows_->row_count(); ++i)
            if (auto model = song_vector_model(rows_->row_data(i)->tracks))
                seed_track_favorites(*model, favorites_, kind);
    if (auto model = song_vector_model(view.get_top_tracks()))
        seed_track_favorites(*model, favorites_, kind);
    if (auto model = song_vector_model(window_->global<ArtistTopTracksView>().get_songs()))
        seed_track_favorites(*model, favorites_, kind);
}

} // namespace slidal
