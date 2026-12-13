#include "library_pages_controller.h"

#include "controllers/ui_error.h"

#include "controllers/library_controller.h"
#include "controllers/card_rows.h"
#include "controllers/song_rows.h"
#include "core/tidal/routes.h"

#include <algorithm>
#include <cctype>
#include <iterator>
#include <numeric>
#include <utility>

namespace slidal
{

namespace
{

std::string to_lower(std::string text)
{
    for (char &character : text)
        character = static_cast<char>(std::tolower(static_cast<unsigned char>(character)));
    return text;
}

bool matches(const tidal::MediaCard &card, const std::string &needle)
{
    if (needle.empty())
        return true;
    return to_lower(card.title).find(needle) != std::string::npos || to_lower(card.subtitle).find(needle) != std::string::npos;
}

int compare_integer(std::int64_t lhs, std::int64_t rhs)
{
    return lhs == rhs ? 0 : lhs < rhs ? -1
                                      : 1;
}

int compare_artist_lists(const std::vector<std::string> &lhs, const std::vector<std::string> &rhs,
                         const TextCollator &collator)
{
    const std::size_t shared = std::min(lhs.size(), rhs.size());
    for (std::size_t index = 0; index < shared; ++index)
        if (const int result = collator.compare(lhs[index], rhs[index]); result != 0)
            return result;

    if (lhs.size() == rhs.size())
        return 0;
    return lhs.size() < rhs.size() ? -1 : 1;
}

int compare_cards(const tidal::MediaCard &lhs, const tidal::MediaCard &rhs, CollectionSort field,
                  const TextCollator &collator)
{
    switch (field) {
    case CollectionSort::DateAdded:
        return compare_integer(lhs.added_at, rhs.added_at);
    case CollectionSort::Updated:
        return compare_integer(lhs.updated_at, rhs.updated_at);
    case CollectionSort::Alphabetical:
        return collator.compare(lhs.title, rhs.title);
    case CollectionSort::Artist:
        return compare_artist_lists(lhs.artist_names, rhs.artist_names, collator);
    case CollectionSort::ReleaseDate:
        return collator.compare(lhs.release_date, rhs.release_date);
    }
    return 0;
}

bool default_sort_ascending(CollectionSort field)
{
    return field == CollectionSort::Alphabetical || field == CollectionSort::Artist;
}

template <typename Fn>
void with_card_global(slint::ComponentHandle<AppWindow> &window,
                      LibraryPagesController::ViewKind kind, Fn &&fn)
{
    if (kind == LibraryPagesController::ViewKind::albums)
        fn(window->global<LibraryAlbumsView>());
    else if (kind == LibraryPagesController::ViewKind::profiles)
        fn(window->global<LibraryProfilesView>());
    else if (kind == LibraryPagesController::ViewKind::folder)
        fn(window->global<LibraryFolderView>());
    else if (kind == LibraryPagesController::ViewKind::videos)
        fn(window->global<LibraryVideosView>());
    else if (kind == LibraryPagesController::ViewKind::mixes)
        fn(window->global<LibraryMixesView>());
    else
        fn(window->global<LibraryPlaylistsView>());
}

} // namespace

LibraryPagesController::LibraryPagesController(tidal::TidalClient &client,
                                               tidal::FavoritesService &favorites,
                                               LibraryController &library, CoverLoader &covers,
                                               std::shared_ptr<const TextCollator> collator,
                                               slint::ComponentHandle<AppWindow> window)
    : client_(client), favorites_(favorites), library_(library), covers_(covers),
      collator_(std::move(collator)), window_(std::move(window)),
      tracks_sort_(std::make_shared<SongSortState>(collator_))
{
    view_for(ViewKind::playlists).sort_field = CollectionSort::Updated;
    view_for(ViewKind::mixes).sort_field = CollectionSort::Updated;
    view_for(ViewKind::folder).sort_field = CollectionSort::Updated;
}

void LibraryPagesController::open(LibrarySection section)
{
    switch (section) {
    case LibrarySection::Tracks:
        open_tracks();
        break;
    case LibrarySection::Albums:
        open_card_view(ViewKind::albums, NavPage::LibraryAlbums);
        break;
    case LibrarySection::Profiles:
        open_card_view(ViewKind::profiles, NavPage::LibraryProfiles);
        break;
    case LibrarySection::Playlists:
        open_collection(ViewKind::playlists, NavPage::LibraryPlaylists);
        break;
    case LibrarySection::Mixes:
        open_collection(ViewKind::mixes, NavPage::LibraryMixes);
        break;
    case LibrarySection::Videos:
        open_card_view(ViewKind::videos, NavPage::LibraryVideos);
        break;
    }
}

void LibraryPagesController::open_tracks()
{
    window_->global<Navigation>().set_page(NavPage::LibraryTracks);

    ++tracks_generation_;
    tracks_removed_.clear();
    tracks_paging_ = true;
    tracks_next_order_ = 0;
    // Keep playback indices and sorting tied to the visible model until all pages arrive.
    if (window_->get_retain_library_content() && tracks_model_ && tracks_model_->row_count() > 0) {
        replacement_tracks_.emplace();
        fetch_tracks_page(tracks_generation_, {});
        return;
    }
    replacement_tracks_.reset();
    tracks_sort_->active = false;
    tracks_model_ = std::make_shared<slint::VectorModel<Song>>(std::vector<Song>{});
    tracks_sorted_ = std::make_shared<slint::SortModel<Song>>(tracks_model_,
                                                              song_comparator(tracks_sort_));

    auto &view = window_->global<LibraryTracksView>();
    view.invoke_clear();
    view.set_songs(tracks_sorted_);
    view.set_sort_column(tracks_sort_->column);
    view.set_sort_ascending(tracks_sort_->ascending);
    view.set_loading(true);

    fetch_tracks_page(tracks_generation_, {});
}

void LibraryPagesController::fetch_tracks_page(std::uint64_t generation, std::string cursor)
{
    tidal::Params params = {
        {"include", "items, items.artists, items.albums, items.albums.coverArt"},
    };
    if (!cursor.empty())
        params.emplace_back("page[cursor]", std::move(cursor));

    client_.get_json<tidal::PlaylistItemsPage>(
        tidal::routes::user_tracks(), std::move(params), tidal::parse_playlist_items,
        [this, generation](tidal::PlaylistItemsPage page) {
            if (generation != tracks_generation_)
                return;

            const std::size_t first_row = tracks_model_->row_count();
            for (const auto &track : page.tracks) {
                if (tracks_removed_.contains(track.id))
                    continue;
                const auto id = std::to_string(track.id);
                Song song = to_song(track, !favorites_.is_ready(tidal::fav_kind::track) || favorites_.is_favorite(tidal::fav_kind::track, id));
                song.order = tracks_next_order_++;
                if (replacement_tracks_)
                    replacement_tracks_->push_back(std::move(song));
                else
                    tracks_model_->push_back(std::move(song));
            }
            if (!replacement_tracks_)
                attach_song_covers(first_row);

            auto &view = window_->global<LibraryTracksView>();
            view.set_loading(false);

            if (!page.next_cursor.empty()) {
                fetch_tracks_page(generation, std::move(page.next_cursor));
                return;
            }

            if (replacement_tracks_) {
                tracks_model_->set_vector(std::move(*replacement_tracks_));
                replacement_tracks_.reset();
                attach_song_covers(0);
            }
            tracks_paging_ = false;
            tracks_removed_.clear();
            tracks_sort_->active = true;
            if (tracks_sorted_)
                tracks_sorted_->reset();
            view.set_complete(true);
        },
        [this, generation](tidal::Error error) {
            if (generation != tracks_generation_)
                return;

            const bool refreshing = replacement_tracks_.has_value();
            replacement_tracks_.reset();
            auto &view = window_->global<LibraryTracksView>();
            view.set_loading(false);
            view.set_complete(true);
            tracks_paging_ = false;
            tracks_removed_.clear();
            tracks_sort_->active = true;
            if (tracks_sorted_)
                tracks_sorted_->reset();
            if (refreshing) {
                if (window_->global<Navigation>().get_page() == NavPage::LibraryTracks)
                    window_->global<Notifier>().invoke_show(window_->global<UiMessages>().invoke_could_not_load_tracks(),
                                                           NotificationSeverity::Warning);
                return;
            }
            if (tracks_model_->row_count() > 0)
                return;

            view.set_error(ui_error(window_, error.message,
                         window_->global<UiMessages>().invoke_could_not_load_tracks()));
        });
}

void LibraryPagesController::attach_song_covers(std::size_t first_row)
{
    slidal::attach_song_covers(covers_, tracks_model_, first_row,
                               [this](std::size_t index, const Song &row) {
                                   return [this, generation = tracks_generation_, index, order = row.order](slint::Image image) {
                                       if (generation != tracks_generation_)
                                           return;
                                       if (auto song = tracks_model_->row_data(index);
                                           song && song->order == order) {
                                           song->cover = std::move(image);
                                           tracks_model_->set_row_data(index, *song);
                                           return;
                                       }
                                       std::size_t first = 0;
                                       std::size_t last = tracks_model_->row_count();
                                       while (first < last) {
                                           const auto middle = first + (last - first) / 2;
                                           const auto song = tracks_model_->row_data(middle);
                                           if (song->order < order)
                                               first = middle + 1;
                                           else
                                               last = middle;
                                       }
                                       if (auto song = tracks_model_->row_data(first);
                                           song && song->order == order) {
                                           song->cover = std::move(image);
                                           tracks_model_->set_row_data(first, *song);
                                       }
                                   };
                               });
}

void LibraryPagesController::open_card_view(ViewKind kind, NavPage page)
{
    window_->global<Navigation>().set_page(page);

    reset_cards(kind, window_->get_retain_library_content());
    publish_sort_state(kind);

    fetch_cards_page(kind, {});
}

void LibraryPagesController::fetch_cards_page(ViewKind kind, std::string cursor)
{
    tidal::Route route;
    tidal::Params params;
    std::optional<tidal::MediaCardPage> (*parse)(simdjson::dom::element);

    switch (kind) {
    case ViewKind::albums:
        route = tidal::routes::user_albums();
        params = {{"include", "items, items.coverArt, items.artists"}};
        parse = &tidal::parse_collection_albums;
        break;
    case ViewKind::videos:
        route = tidal::routes::user_videos();
        params = {{"include", "items, items.thumbnailArt"}};
        parse = &tidal::parse_collection_videos;
        break;
    case ViewKind::profiles:
        route = tidal::routes::user_artists();
        params = {{"include", "items, items.profileArt"}};
        parse = &tidal::parse_collection_artists;
        break;
    default:
        return;
    }

    if (!cursor.empty())
        params.emplace_back("page[cursor]", std::move(cursor));

    const std::uint64_t generation = view_for(kind).generation;

    client_.get_json<tidal::MediaCardPage>(std::move(route), std::move(params), parse, [this, kind, generation](tidal::MediaCardPage page) {
            auto &view = view_for(kind);
            if (generation != view.generation)
                return;

            auto &target = view.replacement ? *view.replacement : view.all;
            const auto first_card = target.size();
            target.insert(target.end(), std::make_move_iterator(page.cards.begin()),
                          std::make_move_iterator(page.cards.end()));
            if (!view.replacement) {
                view.order_dirty = true;
                publish_cards(kind);
                schedule_cover_patches(kind, first_card);
            }

            if (!page.next_cursor.empty()) {
                if (!view.replacement && !view.all.empty())
                    finish_cards(kind);
                fetch_cards_page(kind, std::move(page.next_cursor));
            } else {
                finish_cards(kind);
            } }, [this, kind, generation](tidal::Error error) {
            if (generation == view_for(kind).generation)
                finish_cards(kind, ui_error(window_, error.message,
                         window_->global<UiMessages>().invoke_could_not_load_collection())); });
}

void LibraryPagesController::open_collection(ViewKind kind, NavPage page)
{
    window_->global<Navigation>().set_page(page);
    reset_cards(kind, window_->get_retain_library_content());
    publish_sort_state(kind);
    const auto &library = window_->global<Library>();
    if (!library.get_loading() && !library.get_error().empty())
        library_.refresh();
    else
        collection_page(library_.collection(), false);
}

void LibraryPagesController::collection_page(const tidal::LibrarySnapshot &page, bool reset)
{
    const auto active = window_->global<Navigation>().get_page();
    if (active != NavPage::LibraryPlaylists && active != NavPage::LibraryMixes)
        return;

    const auto kind = active == NavPage::LibraryMixes ? ViewKind::mixes : ViewKind::playlists;
    auto &view = view_for(kind);
    if (reset) {
        if (window_->get_retain_library_content() && !view.all.empty()) {
            reset_cards(kind, true);
            return;
        }
        ++view.generation;
        view.replacement.reset();
        view.all.clear();
        view.order_dirty = true;
        publish_cards(kind);
        with_card_global(window_, kind, [](auto &global) {
            global.set_loading(true);
            global.set_error(slint::SharedString{});
        });
        return;
    }

    append_snapshot(kind, page);
    const auto &library = window_->global<Library>();
    if ((!view.replacement && !view.all.empty()) || !library.get_loading())
        finish_cards(kind, library.get_error());
}

void LibraryPagesController::open_folder(std::string_view id)
{
    const bool same_folder = folder_id_ == id;
    folder_id_ = std::string{id};
    window_->global<Navigation>().set_page(NavPage::Folder);
    reset_cards(ViewKind::folder, same_folder && window_->get_retain_library_content());
    publish_sort_state(ViewKind::folder);

    auto &view = window_->global<LibraryFolderView>();
    view.set_folder_id(slint::SharedString{folder_id_});
    view.set_title(slint::SharedString{folder_title(folder_id_)});
    fetch_folder_page(view_for(ViewKind::folder).generation, {});
}

void LibraryPagesController::refresh_current()
{
    const auto active = window_->global<Navigation>().get_page();
    if (active == NavPage::LibraryPlaylists || active == NavPage::LibraryMixes)
        library_.refresh();
    else
        refresh_folder();
}

void LibraryPagesController::refresh_folder()
{
    if (window_->global<Navigation>().get_page() == NavPage::Folder)
        open_folder(folder_id_);
}

void LibraryPagesController::fetch_folder_page(std::uint64_t generation, std::string cursor)
{
    constexpr auto kind = ViewKind::folder;
    tidal::Params params{{"sort", "-lastModifiedAt"},
                         {"include", "items.coverArt, items.owners, items.ownerProfiles"}};
    if (!cursor.empty())
        params.emplace_back("page[cursor]", std::move(cursor));

    client_.get_json<tidal::LibrarySnapshot>(
        tidal::routes::folder_items(folder_id_), std::move(params), tidal::parse_library,
        [this, generation](tidal::LibrarySnapshot page) {
            auto &view = view_for(kind);
            if (generation != view.generation)
                return;
            append_snapshot(kind, page);
            if ((!view.replacement && !view.all.empty()) || page.next_cursor.empty())
                finish_cards(kind);
            if (!page.next_cursor.empty())
                fetch_folder_page(generation, std::move(page.next_cursor));
        },
        [this, generation](tidal::Error error) {
            if (generation == view_for(kind).generation)
                finish_cards(kind, ui_error(window_, error.message,
                         window_->global<UiMessages>().invoke_could_not_load_folder()));
        });
}

void LibraryPagesController::append_snapshot(ViewKind kind, const tidal::LibrarySnapshot &page)
{
    auto &view = view_for(kind);
    auto &target = view.replacement ? *view.replacement : view.all;
    const auto first_card = target.size();
    if (kind == ViewKind::mixes) {
        for (const auto &mix : page.mixes) {
            tidal::MediaCard card;
            card.id = mix.id;
            card.title = mix.title;
            card.subtitle = mix.description;
            card.cover = mix.cover;
            card.added_at = mix.added_at;
            card.updated_at = mix.last_modified_at;
            card.kind = tidal::MediaCardKind::mix;
            target.push_back(std::move(card));
        }
    } else {
        for (const auto &folder : page.folders) {
            tidal::MediaCard card;
            card.id = folder.id;
            card.title = folder.name;
            card.item_count = folder.number_of_items;
            card.subtitle = std::to_string(folder.number_of_items) + (folder.number_of_items == 1 ? " playlist" : " playlists");
            card.added_at = folder.added_at;
            card.updated_at = folder.last_modified_at;
            card.kind = tidal::MediaCardKind::folder;
            target.push_back(std::move(card));
        }
        for (const auto &playlist : page.playlists) {
            tidal::MediaCard card;
            card.id = playlist.id;
            card.title = playlist.title;
            card.subtitle = playlist.owner_name;
            card.item_count = playlist.number_of_items;
            card.duration = playlist.duration;
            card.cover = playlist.cover;
            card.added_at = playlist.added_at;
            card.updated_at = playlist.last_modified_at;
            card.kind = tidal::MediaCardKind::playlist;
            card.owner_id = playlist.owner_id;
            target.push_back(std::move(card));
        }
    }
    if (!view.replacement && view.all.size() != first_card) {
        view.order_dirty = true;
        publish_cards(kind);
        schedule_cover_patches(kind, first_card);
    }
}

std::string LibraryPagesController::folder_title(const std::string &id) const
{
    const auto folders = window_->global<Library>().get_folders();
    if (!folders)
        return {};

    for (std::size_t index = 0; index < folders->row_count(); ++index) {
        const FolderRef row = folders->row_data(index).value();
        if (std::string_view{row.id} == id)
            return std::string{row.title};
    }
    return {};
}

void LibraryPagesController::publish_cards(ViewKind kind)
{
    CardView &view = view_for(kind);
    if (view.order_dirty)
        rebuild_order(kind);

    const std::string needle = to_lower(view.filter);

    std::vector<MediaCardRef> rows;
    rows.reserve(view.order.size());
    view.index_by_id.clear();

    for (std::size_t index : view.order) {
        const tidal::MediaCard &card = view.all[index];
        if (!matches(card, needle))
            continue;
        view.index_by_id.emplace(card.id, rows.size());
        auto cover = covers_.get(tidal::cover_url(card.cover, k_card_cover_size));
        auto row = to_card_ref(card, std::move(cover));
        if (kind == ViewKind::albums && row.release_year.size() == 4) {
            std::string info{row.release_year};
            if (!card.subtitle.empty() && card.subtitle != info)
                info += " · " + card.subtitle;
            row.release_info = slint::SharedString{info};
        }
        rows.push_back(std::move(row));
    }

    if (!view.cards) {
        view.cards = std::make_shared<slint::VectorModel<MediaCardRef>>(std::move(rows));
        with_card_global(window_, kind, [&](auto &global) { global.set_cards(view.cards); });
    } else {
        view.cards->set_vector(std::move(rows));
    }
}

void LibraryPagesController::finish_cards(ViewKind kind, slint::SharedString error)
{
    auto &view = view_for(kind);
    if (view.replacement) {
        if (error.empty()) {
            view.all = std::move(*view.replacement);
            view.order_dirty = true;
            publish_cards(kind);
            schedule_cover_patches(kind, 0);
        } else {
            window_->global<Notifier>().invoke_show(error, NotificationSeverity::Warning);
        }
        view.replacement.reset();
    }
    const bool show_error = view.all.empty() && !error.empty();
    with_card_global(window_, kind, [&](auto &global) {
        global.set_loading(false);
        global.set_error(show_error ? error : slint::SharedString{});
    });
}

void LibraryPagesController::reset_cards(ViewKind kind, bool retain_current)
{
    auto &view = view_for(kind);
    ++view.generation;
    if (retain_current && !view.all.empty()) {
        view.replacement.emplace();
        return;
    }
    view.replacement.reset();
    view.all.clear();
    view.index_by_id.clear();
    view.order.clear();
    view.order_dirty = true;
    view.filter.clear();
    view.cards.reset();
    with_card_global(window_, kind, [](auto &global) {
        global.invoke_clear();
        global.set_loading(true);
    });
}

void LibraryPagesController::clear()
{
    ++tracks_generation_;
    replacement_tracks_.reset();
    tracks_model_.reset();
    tracks_sorted_.reset();
    tracks_removed_ = {};
    tracks_paging_ = false;
    *tracks_sort_ = SongSortState{collator_};
    window_->global<LibraryTracksView>().invoke_clear();
    folder_id_.clear();

    for (std::size_t index = 0; index < views_.size(); ++index) {
        const auto kind = static_cast<ViewKind>(index);
        reset_cards(kind);
        auto &view = view_for(kind);
        view.all = std::vector<tidal::MediaCard>{};
        view.order = std::vector<std::size_t>{};
        view.index_by_id = std::unordered_map<std::string, std::size_t>{};
    }
}

void LibraryPagesController::publish_sort_state(ViewKind kind)
{
    const CardView &view = view_for(kind);
    with_card_global(window_, kind,
                     [&](auto &global) {
                         global.set_sort_field(view.sort_field);
                         global.set_sort_ascending(view.sort_ascending);
                     });
}

void LibraryPagesController::rebuild_order(ViewKind kind)
{
    CardView &view = view_for(kind);
    view.order.resize(view.all.size());
    std::iota(view.order.begin(), view.order.end(), std::size_t{0});

    std::stable_sort(
        view.order.begin(), view.order.end(),
        [&](std::size_t lhs, std::size_t rhs) {
            const tidal::MediaCard &left = view.all[lhs];
            const tidal::MediaCard &right = view.all[rhs];
            if (left.kind == tidal::MediaCardKind::folder && right.kind != tidal::MediaCardKind::folder)
                return true;
            if (right.kind == tidal::MediaCardKind::folder && left.kind != tidal::MediaCardKind::folder)
                return false;

            const int result = compare_cards(left, right, view.sort_field, *collator_);
            if (result == 0)
                return false;
            return view.sort_ascending ? result < 0 : result > 0;
        });
    view.order_dirty = false;
}

void LibraryPagesController::schedule_cover_patches(ViewKind kind, std::size_t first_card)
{
    const auto &view = view_for(kind);
    for (std::size_t index = first_card; index < view.all.size(); ++index) {
        const auto &card = view.all[index];
        const std::string url = tidal::cover_url(card.cover, k_card_cover_size);
        if (url.empty() || covers_.get(url).size().width > 0)
            continue;

        covers_.when_ready(url,
                           [this, kind, generation = view.generation, id = card.id](slint::Image image) {
                               CardView &view = view_for(kind);
                               if (generation != view.generation)
                                   return;
                               const auto found = view.index_by_id.find(id);
                               if (found == view.index_by_id.end() || !view.cards)
                                   return;

                               const std::size_t index = found->second;
                               if (index >= view.cards->row_count())
                                   return;

                               MediaCardRef row = view.cards->row_data(index).value();
                               row.cover = std::move(image);
                               view.cards->set_row_data(index, row);
                           });
    }
}

void LibraryPagesController::set_filter(ViewKind kind, std::string text)
{
    view_for(kind).filter = std::move(text);
    publish_cards(kind);
}

void LibraryPagesController::set_sort(ViewKind kind, CollectionSort field)
{
    CardView &view = view_for(kind);
    const auto remembered = view.sort_ascending_by_field.find(field);
    if (view.sort_field == field)
        view.sort_ascending = !view.sort_ascending;
    else if (remembered != view.sort_ascending_by_field.end())
        view.sort_ascending = remembered->second;
    else
        view.sort_ascending = default_sort_ascending(field);

    view.sort_ascending_by_field[field] = view.sort_ascending;
    view.sort_field = field;
    view.order_dirty = true;
    publish_sort_state(kind);
    publish_cards(kind);
}

void LibraryPagesController::set_track_favorite(int track_id, bool favorite)
{
    if (replacement_tracks_) {
        for (auto &song : *replacement_tracks_) {
            if (song.track.id == track_id && !song.track.is_video)
                song.is_favorite = favorite;
        }
    }
    if (tracks_model_)
        apply_track_favorite(*tracks_model_, track_id, favorite);
}

void LibraryPagesController::refresh_favorite_collection(tidal::fav_kind kind)
{
    const auto active = window_->global<Navigation>().get_page();
    if (kind == tidal::fav_kind::album && active == NavPage::LibraryAlbums)
        open_card_view(ViewKind::albums, active);
    else if (kind == tidal::fav_kind::artist && active == NavPage::LibraryProfiles)
        open_card_view(ViewKind::profiles, active);
    else if (kind == tidal::fav_kind::video && active == NavPage::LibraryVideos)
        open_card_view(ViewKind::videos, active);
}

void LibraryPagesController::commit_track_favorite(int track_id, bool favorite)
{
    const bool active = window_->global<Navigation>().get_page() == NavPage::LibraryTracks;
    if (active && (favorite || tracks_paging_)) {
        open_tracks();
        return;
    }

    if (favorite || !tracks_model_)
        return;
    if (tracks_paging_)
        tracks_removed_.insert(track_id);
    for (std::size_t index = tracks_model_->row_count(); index > 0; --index)
        if (tracks_model_->row_data(index - 1)->track.id == track_id)
            tracks_model_->erase(index - 1);
}

void LibraryPagesController::sort_tracks(SongSort column, bool ascending)
{
    tracks_sort_->column = column;
    tracks_sort_->ascending = ascending;

    auto &view = window_->global<LibraryTracksView>();
    view.set_sort_column(column);
    view.set_sort_ascending(ascending);

    if (tracks_sorted_)
        tracks_sorted_->reset();
}

} // namespace slidal
