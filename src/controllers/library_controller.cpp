#include "library_controller.h"

#include "controllers/ui_error.h"

#include "controllers/song_rows.h"
#include "core/app_paths.h"
#include "core/tidal/json.h"
#include "core/tidal/routes.h"

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <iterator>
#include <memory>
#include <optional>
#include <string_view>
#include <utility>
#include <vector>

namespace slidal
{

namespace
{

struct Account {
    std::string id;
    std::string country;
    std::string name;
};

std::string account_name(simdjson::dom::element attributes)
{
    auto name = tidal::json::str(attributes, "displayName");
    if (name.empty()) {
        name = tidal::json::str(attributes, "firstName");
        auto last = tidal::json::str(attributes, "lastName");
        if (!last.empty())
            name += (name.empty() ? "" : " ") + last;
    }
    if (name.empty())
        name = tidal::json::str(attributes, "username");
    return name.find('@') == std::string::npos ? name : std::string{};
}

std::optional<Account> parse_account(simdjson::dom::element root)
{
    const auto data = tidal::json::field(root, "data");
    if (!data)
        return std::nullopt;
    const std::string id = tidal::json::str(*data, "id");
    if (id.empty())
        return std::nullopt;
    const auto attributes = tidal::json::field(*data, "attributes");
    return Account{id, attributes ? tidal::json::str(*attributes, "country") : "",
                   attributes ? account_name(*attributes) : ""};
}

struct AccountProfile {
    std::string name;
    std::string picture;
};

std::optional<AccountProfile> parse_profile(simdjson::dom::element root)
{
    auto id = tidal::json::str(root, "picture");
    std::string picture;
    if (!id.empty() && id.find_first_not_of("0123456789abcdefABCDEF-") == std::string::npos) {
        std::replace(id.begin(), id.end(), '-', '/');
        picture = "https://resources.tidal.com/images/" + id + "/100x100.jpg";
    }
    return AccountProfile{account_name(root), std::move(picture)};
}

std::optional<std::string> parse_plan(simdjson::dom::element root)
{
    const auto subscription = tidal::json::field(root, "subscription");
    if (!subscription)
        return std::nullopt;
    auto name = tidal::json::str(*subscription, "name");
    if (name.empty()) {
        name = tidal::json::str(*subscription, "type");
        std::replace(name.begin(), name.end(), '_', ' ');
    }
    return name;
}

std::string collaborator_initials(std::string_view name)
{
    std::string initials;
    bool starts_word = true;
    for (unsigned char character : name) {
        if (!std::isalnum(character)) {
            starts_word = true;
            continue;
        }
        if (!starts_word)
            continue;
        initials.push_back(static_cast<char>(std::toupper(character)));
        starts_word = false;
        if (initials.size() == 2)
            break;
    }
    return initials.empty() ? std::string{"?"} : initials;
}

constexpr std::size_t max_cached_playlists = 4;
constexpr std::size_t max_cached_rows = 10000;

std::shared_ptr<slint::VectorModel<Song>> songs_model(std::vector<Song> songs)
{
    return std::make_shared<slint::VectorModel<Song>>(std::move(songs));
}

} // namespace

LibraryController::LibraryController(tidal::TidalClient &client, tidal::FavoritesService &favorites,
                                     CoverLoader &covers,
                                     std::shared_ptr<const TextCollator> collator,
                                     slint::ComponentHandle<AppWindow> window, SettingsStore &settings)
    : client_(client), favorites_(favorites), covers_(covers), collator_(std::move(collator)),
      window_(std::move(window)), snapshots_(playlist_snapshots_dir()), settings_(settings),
      playlist_sort_(std::make_shared<SongSortState>(collator_))
{
    auto &columns = window_->global<SongColumns>();
    auto publish_weights = [this](const std::array<int, 4> &weights) {
        window_->global<SongColumns>().set_weights(std::make_shared<slint::VectorModel<int>>(
            std::vector<int>(weights.begin(), weights.end())));
    };
    publish_weights(settings_.get().playlist_column_weights);
    window_->global<Library>().on_request_account_details([this] { request_account_details(); });
    window_->global<Library>().on_retry_collection([this] {
        const auto &library = window_->global<Library>();
        if (!library.get_loading() && !library.get_error().empty())
            refresh();
    });
    window_->global<PlaylistPicker>().on_retry([this] { ensure_picker_playlists(); });
    columns.on_resize([this, publish_weights](TrackColumn a, int first, TrackColumn b, int second) {
        auto weights = settings_.get().playlist_column_weights;
        const auto index = [](TrackColumn id) {
            return id == TrackColumn::Title ? 0 : id == TrackColumn::Artists ? 1 : id == TrackColumn::Album ? 2 : 3;
        };
        weights[index(a)] = first;
        weights[index(b)] = second;
        settings_.set_playlist_column_weights(weights);
        publish_weights(weights);
    });
    columns.on_reset_widths([this, publish_weights] {
        settings_.set_playlist_column_weights({});
        publish_weights({});
    });
    window_->global<Player>().on_add_album_to_queue([this](const slint::SharedString &id) {
        if (id.empty())
            return;
        pending_album_ids_.push_back(std::string{id});
        if (pending_album_ids_.size() == 1)
            load_next_queued_album();
    });
    window_->global<PlaylistView>().on_request_cover([this](int index, const slint::SharedString &url) {
        if (index < 0 || url.empty())
            return;
        visible_cover_requests_.insert_or_assign(static_cast<size_t>(index), std::string{url});
        if (!cover_timer_.running())
            cover_timer_.start(slint::TimerMode::SingleShot, std::chrono::milliseconds(0), [this] { load_visible_covers(); });
    });
}

void LibraryController::set_on_collection_page(
    std::function<void(const tidal::LibrarySnapshot &, bool)> listener)
{
    on_collection_page_ = std::move(listener);
}

void LibraryController::set_on_user_identified(std::function<void(std::string_view, std::string_view)> listener)
{
    on_user_identified_ = std::move(listener);
}

void LibraryController::refresh()
{
    const auto generation = ++library_generation_;
    if (user_id_.empty())
        fetch_user_id();

    collection_ = {};
    playlist_refs_ = std::make_shared<slint::VectorModel<PlaylistRef>>();
    folder_refs_ = std::make_shared<slint::VectorModel<FolderRef>>();

    auto &library = window_->global<Library>();
    const auto playlists = library.get_playlists();
    const auto folders = library.get_folders();
    const bool retain = window_->get_retain_library_content() && !user_id_.empty()
        && ((playlists && playlists->row_count()) || (folders && folders->row_count()));
    if (!retain) {
        library.set_playlists(playlist_refs_);
        library.set_folders(folder_refs_);
    }
    library.set_loading(true);
    reset_picker_playlists();
    library.set_error(slint::SharedString{});
    if (on_collection_page_)
        on_collection_page_(collection_, true);

    fetch_library_page(generation, {});
}

void LibraryController::fetch_user_id()
{
    identifying_user_ = true;
    const auto finish = [this] {
        identifying_user_ = false;
        if (auto open = std::exchange(pending_playlist_open_, {}))
            open();
        queue_missing_snapshots();
    };
    client_.get_json<Account>(
        tidal::routes::me_user(), {}, parse_account,
        [this, generation = library_generation_, finish](Account account) {
            if (generation != library_generation_)
                return;
            const bool received_identity = user_id_ != account.id;
            user_id_ = std::move(account.id);
            if (received_identity && !user_id_.empty()) {
                for (const auto &[playlist, choice] : pending_sorts_)
                    settings_.set_playlist_sort(user_id_, playlist, choice);
                pending_sorts_.clear();
                if (playlist_songs_ && !pending_playlist_open_) {
                    restore_sort(std::string(window_->global<PlaylistView>().get_playlist_id()));
                    publish_playlist_songs();
                }
            }
            window_->global<Library>().set_account_name(slint::SharedString{account.name});
            window_->global<Library>().set_user_id(slint::SharedString{user_id_});
            if (received_identity && !user_id_.empty() && on_user_identified_)
                on_user_identified_(user_id_, account.country);
            if (!current_owner_id_.empty() && window_->global<Navigation>().get_page() == NavPage::Playlist) {
                auto &view = window_->global<PlaylistView>();
                view.set_is_owned(current_owner_id_ == user_id_);
                view.set_is_collaborator(current_collaborator_ids_.count(user_id_) != 0);
            }
            finish();
        },
        [this, generation = library_generation_, finish](tidal::Error) {
            if (generation != library_generation_)
                return;
            if (user_id_.empty() && on_user_identified_)
                on_user_identified_({}, {});
            finish();
        });
}

void LibraryController::request_account_details()
{
    if (account_details_requested_ || user_id_.empty())
        return;
    account_details_requested_ = true;
    // Both lookups are optional. The menu can already show the identity from users/me.
    client_.get_json<AccountProfile>(
        tidal::routes::account_profile(user_id_), {}, parse_profile,
        [this, id = user_id_](AccountProfile profile) {
            if (id != user_id_)
                return;
            auto &library = window_->global<Library>();
            if (!profile.name.empty())
                library.set_account_name(slint::SharedString{profile.name});
            if (profile.picture.empty())
                return;
            auto image = covers_.get(profile.picture);
            if (image.size().width > 0) {
                library.set_account_picture(image);
                return;
            }
            covers_.when_ready(profile.picture, [this, id](slint::Image picture) {
                if (id == user_id_)
                    window_->global<Library>().set_account_picture(picture);
            });
        },
        [](tidal::Error) {});
    client_.get_json<std::string>(
        tidal::routes::account_subscription(user_id_), {}, parse_plan,
        [this, id = user_id_](std::string plan) {
            if (id == user_id_ && !plan.empty())
                window_->global<Library>().set_account_plan(slint::SharedString{plan});
        },
        [](tidal::Error) {});
}

void LibraryController::fetch_library_page(std::uint64_t generation, std::string cursor)
{
    tidal::Params params = {
        {"collectionView", "FOLDERS"},
        {"sort", "-lastModifiedAt"},
        {"include", "items.coverArt, items.owners, items.ownerProfiles"},
    };
    if (!cursor.empty())
        params.emplace_back("page[cursor]", std::move(cursor));

    client_.get_json<tidal::LibrarySnapshot>(
        tidal::routes::user_playlists(), std::move(params), tidal::parse_library,
        [this, generation](tidal::LibrarySnapshot page) {
            if (generation != library_generation_)
                return;

            append_collection(page);
            auto &library = window_->global<Library>();
            if (page.next_cursor.empty()) {
                library.set_playlists(playlist_refs_);
                library.set_folders(folder_refs_);
            }
            library.set_loading(!page.next_cursor.empty());
            if (on_collection_page_)
                on_collection_page_(page, false);

            const auto append = [](auto &dest, auto &source) {
                dest.insert(dest.end(), std::make_move_iterator(source.begin()),
                            std::make_move_iterator(source.end()));
            };
            append(collection_.playlists, page.playlists);
            append(collection_.mixes, page.mixes);
            append(collection_.folders, page.folders);

            if (!page.next_cursor.empty())
                fetch_library_page(generation, std::move(page.next_cursor));
            else {
                if (window_->global<PlaylistPicker>().get_visible())
                    ensure_picker_playlists();
                queue_missing_snapshots();
            }
        },
        [this, generation](tidal::Error error) {
            if (generation != library_generation_)
                return;

            auto &library = window_->global<Library>();
            library.set_loading(false);
            library.set_error(ui_error(window_, error.message,
                         window_->global<UiMessages>().invoke_could_not_load_playlists()));
            if (window_->global<PlaylistPicker>().get_visible())
                ensure_picker_playlists();
            if (on_collection_page_)
                on_collection_page_(tidal::LibrarySnapshot{}, false);
        });
}

void LibraryController::reset_picker_playlists()
{
    extra_playlists_.reset();
    picker_ids_.clear();
    auto &picker = window_->global<PlaylistPicker>();
    picker.set_extra_playlists(std::make_shared<slint::VectorModel<PlaylistRef>>());
    picker.set_loading(false);
    picker.set_error({});
}

void LibraryController::ensure_picker_playlists()
{
    const auto &library = window_->global<Library>();
    auto &picker = window_->global<PlaylistPicker>();
    if (library.get_loading() || picker.get_loading())
        return;
    // The sidebar uses the folder view. Only fetch the flat collection if it can add missing rows.
    if (collection_.folders.empty() && library.get_error().empty())
        return;
    if (extra_playlists_ && picker.get_error().empty())
        return;
    if (!extra_playlists_) {
        extra_playlists_ = std::make_shared<slint::VectorModel<PlaylistRef>>();
        picker.set_extra_playlists(extra_playlists_);
        for (const auto &playlist : collection_.playlists)
            picker_ids_.insert(playlist.id);
    }
    picker.set_loading(true);
    picker.set_error({});
    fetch_picker_page(library_generation_, {});
}

void LibraryController::fetch_picker_page(std::uint64_t generation, std::string cursor)
{
    tidal::Params params = {{"sort", "-lastModifiedAt"}, {"include", "items.coverArt"}};
    if (!cursor.empty())
        params.emplace_back("page[cursor]", std::move(cursor));
    client_.get_json<tidal::LibrarySnapshot>(
        tidal::routes::user_playlists(), std::move(params), tidal::parse_library,
        [this, generation](tidal::LibrarySnapshot page) {
            if (generation != library_generation_)
                return;
            for (const auto &playlist : page.playlists) {
                if (!playlist.id.empty() && picker_ids_.insert(playlist.id).second)
                    append_playlist(extra_playlists_, playlist);
            }
            if (!page.next_cursor.empty())
                fetch_picker_page(generation, std::move(page.next_cursor));
            else
                window_->global<PlaylistPicker>().set_loading(false);
        },
        [this, generation](tidal::Error error) {
            if (generation != library_generation_)
                return;
            auto &picker = window_->global<PlaylistPicker>();
            picker.set_loading(false);
            picker.set_error(ui_error(window_, error.message,
                         window_->global<UiMessages>().invoke_could_not_load_playlists()));
        });
}

void LibraryController::append_playlist(const std::shared_ptr<slint::VectorModel<PlaylistRef>> &rows,
                                        const tidal::Playlist &playlist)
{
    const std::string url = tidal::cover_url(playlist.cover, 160);
    auto image = covers_.get(url);
    const bool needs_cover = !url.empty() && image.size().width == 0;
    const auto index = rows->row_count();
    rows->push_back(PlaylistRef{slint::SharedString{playlist.id}, slint::SharedString{playlist.title},
                                playlist.number_of_items, std::move(image), slint::SharedString{playlist.owner_id},
                                slint::SharedString{playlist.owner_name}});
    if (needs_cover) {
        covers_.when_ready(url, [model = std::weak_ptr{rows}, index](slint::Image image) {
            if (const auto target = model.lock()) {
                auto row = target->row_data(index).value();
                row.cover = std::move(image);
                target->set_row_data(index, row);
            }
        });
    }
}

void LibraryController::append_collection(const tidal::LibrarySnapshot &page)
{
    for (const auto &playlist : page.playlists)
        append_playlist(playlist_refs_, playlist);

    for (const auto &folder : page.folders) {
        folder_refs_->push_back(FolderRef{slint::SharedString{folder.id},
                                          slint::SharedString{folder.name},
                                          folder.number_of_items});
    }
}

void LibraryController::select(std::string_view playlist_id)
{
    window_->global<Navigation>().set_page(NavPage::Playlist);
    auto &view = window_->global<PlaylistView>();
    if (playlist_songs_ && std::string_view(view.get_playlist_id()) == playlist_id && !view.get_complete()
        && view.get_error().empty()) {
        if (auto resume = std::exchange(deferred_page_, {}))
            resume();
        return;
    }
    const std::uint64_t generation = ++request_generation_;
    const std::string id{playlist_id};
    if (snapshot_load_ && snapshot_load_->id == id) {
        missing_snapshots_.emplace_front(id, snapshot_load_->modified_at);
        snapshot_load_.reset();
    }

    pending_playlist_open_ = {};
    validating_snapshot_ = false;
    current_items_modified_at_.reset();
    current_owner_id_.clear();
    current_collaborator_ids_.clear();

    view.set_collaborator_count(0);
    view.set_is_collaborator(false);
    view.set_collaborators(
        std::make_shared<slint::VectorModel<CollaboratorRef>>(std::vector<CollaboratorRef>{}));
    view.set_collaborator_avatars(
        std::make_shared<slint::VectorModel<CollaboratorRef>>(std::vector<CollaboratorRef>{}));
    view.set_error(slint::SharedString{});

    const auto found = std::find_if(collection_.playlists.begin(), collection_.playlists.end(),
                                    [playlist_id](const tidal::Playlist &playlist) { return playlist.id == playlist_id; });

    if (found != collection_.playlists.end()) {
        current_items_modified_at_ = found->last_modified_at;
        apply_playlist(*found, generation);
    } else {
        view.invoke_clear();
        view.set_playlist_id(slint::SharedString{id});
        view.set_loading(true);
    }

    auto open = [this, id, generation, known = found != collection_.playlists.end()] {
        if (generation != request_generation_)
            return;
        restore_sort(id);
        load_items(id, generation);
        fetch_playlist_detail(id, generation, known || validating_snapshot_);
    };
    if (user_id_.empty()) {
        playlist_songs_.reset();
        view.set_songs(std::make_shared<PlaylistRows>());
        view.set_loading(true);
        view.set_complete(false);
        pending_playlist_open_ = std::move(open);
        if (!identifying_user_)
            fetch_user_id();
    } else {
        open();
    }
}

void LibraryController::fetch_playlist_detail(std::string playlist_id, std::uint64_t generation,
                                              bool has_cached)
{
    client_.get_json<tidal::Playlist>(
        tidal::routes::playlist(playlist_id),
        {{"include", "coverArt,owners,ownerProfiles,collaborators"}},
        tidal::parse_playlist_detail,
        [this, generation](tidal::Playlist playlist) {
            if (generation != request_generation_)
                return;

            const auto previous = current_items_modified_at_;
            const bool stale = validating_snapshot_ && (previous.value_or(0) == 0
                || previous != playlist.last_modified_at || playlist_songs_->row_count() != static_cast<std::size_t>(playlist.number_of_items));
            validating_snapshot_ = false;
            current_items_modified_at_ = playlist.last_modified_at;
            apply_playlist(playlist, generation);

            if (stale) {
                items_cache_.erase(playlist.id);
                load_items(playlist.id, generation, true);
            } else if (window_->global<PlaylistView>().get_complete() && previous != current_items_modified_at_) {
                snapshots_.save(user_id_, playlist.id, playlist.last_modified_at, playlist_songs_->rows());
            }
            if (auto cached = items_cache_.find(playlist.id); cached != items_cache_.end()) {
                cached->second.modified_at = current_items_modified_at_;
            }
        },
        [this, generation, has_cached](tidal::Error error) {
            if (generation != request_generation_)
                return;
            auto &view = window_->global<PlaylistView>();
            if (error.status == 403 || error.status == 404) {
                forget_playlist(std::string{view.get_playlist_id()});
                view.set_songs(std::make_shared<PlaylistRows>());
                view.set_complete(false);
            } else if (has_cached)
                return;
            view.set_loading(false);
            view.set_error(ui_error(window_, error.message,
                         window_->global<UiMessages>().invoke_could_not_load_playlist()));
        });
}

void LibraryController::apply_playlist(const tidal::Playlist &playlist, std::uint64_t generation)
{
    auto &view = window_->global<PlaylistView>();

    std::string owner = playlist.owner_name;
    if (owner.empty() && playlist.playlist_type == "EDITORIAL")
        owner = "TIDAL";

    view.set_playlist_id(slint::SharedString{playlist.id});
    view.set_title(slint::SharedString{playlist.title});
    view.set_description(slint::SharedString{playlist.description});
    view.set_owner_name(slint::SharedString{owner});
    view.set_owner_artist_id(playlist.owner_artist_id);
    view.set_share_url(slint::SharedString{playlist.share_url});
    view.set_duration_seconds(playlist.duration);
    view.set_total_tracks(playlist.number_of_items);
    current_owner_id_ = playlist.owner_id;

    if (playlist.collaborators_visible) {
        current_collaborator_ids_.clear();
        for (const auto &collaborator : playlist.collaborators)
            current_collaborator_ids_.insert(collaborator.id);
        view.set_collaborator_count(static_cast<int>(playlist.collaborators.size()));

        std::vector<CollaboratorRef> people;
        std::vector<CollaboratorRef> avatars;
        people.reserve(playlist.collaborators.size() + 1);
        if (!playlist.owner_id.empty() || !owner.empty()) {
            people.push_back(CollaboratorRef{
                slint::SharedString{playlist.owner_id},
                slint::SharedString{owner},
                slint::SharedString{collaborator_initials(owner)},
                true,
                !user_id_.empty() && playlist.owner_id == user_id_,
            });
        }
        for (const auto &collaborator : playlist.collaborators) {
            const std::string name = collaborator.username.empty()
                ? std::string{window_->global<UiMessages>().invoke_collaborator().data()}
                : collaborator.username;
            CollaboratorRef person{
                slint::SharedString{collaborator.id},
                slint::SharedString{name},
                slint::SharedString{collaborator_initials(name)},
                false,
                !user_id_.empty() && collaborator.id == user_id_,
            };
            if (avatars.size() < 4)
                avatars.push_back(person);
            people.push_back(std::move(person));
        }
        view.set_collaborators(
            std::make_shared<slint::VectorModel<CollaboratorRef>>(std::move(people)));
        view.set_collaborator_avatars(
            std::make_shared<slint::VectorModel<CollaboratorRef>>(std::move(avatars)));
    }

    view.set_is_owned(!user_id_.empty() && current_owner_id_ == user_id_);
    view.set_is_collaborator(!user_id_.empty() && current_collaborator_ids_.count(user_id_) != 0);
    view.set_is_public(playlist.access_type == "PUBLIC");
    view.set_is_favorite(favorites_.is_favorite(tidal::fav_kind::playlist, playlist.id));

    const std::string url = tidal::cover_url(playlist.cover, 640);
    view.set_cover_url(slint::SharedString{url});
    view.set_cover(covers_.get(url));
    if (!url.empty() && covers_.get(url).size().width == 0) {
        covers_.when_ready(url,
                           [this, generation](slint::Image image) {
                               if (generation == request_generation_)
                                   window_->global<PlaylistView>().set_cover(std::move(image));
                           });
    }
}

void LibraryController::remove_song(const std::string &playlist_id, const std::string &item_id)
{
    skip_snapshot(playlist_id);
    const auto cached = items_cache_.find(playlist_id);
    if (cached == items_cache_.end()) {
        reload_items(playlist_id);
        return;
    }

    auto &songs = cached->second.songs;
    songs.erase(std::remove_if(songs.begin(), songs.end(),
                               [&item_id](const Song &song) { return std::string_view(song.item_id) == item_id; }),
                songs.end());

    cached->second.modified_at.reset();
    snapshots_.save(user_id_, playlist_id, 0, songs);
    if (std::string_view(window_->global<PlaylistView>().get_playlist_id()) != playlist_id)
        return;

    playlist_songs_ = std::make_shared<PlaylistRows>(songs);
    seed_track_favorites(*playlist_songs_, favorites_);
    publish_playlist_songs();

    int duration = 0;
    for (const auto &song : songs)
        duration += song.track.duration;
    window_->global<PlaylistView>().set_duration_seconds(duration);
    window_->global<PlaylistView>().set_total_tracks(static_cast<int>(songs.size()));
}

void LibraryController::forget_playlist(std::string_view playlist_id)
{
    skip_snapshot(playlist_id);
    snapshots_.erase(user_id_, playlist_id);
    items_cache_.erase(std::string{playlist_id});
    if (std::string_view(window_->global<PlaylistView>().get_playlist_id()) == playlist_id) {
        ++request_generation_;
        deferred_page_ = {};
        pending_playlist_open_ = {};
        playlist_retry_.stop();
        validating_snapshot_ = false;
        playlist_songs_.reset();
        playlist_sorted_.reset();
    }
}

void LibraryController::reload_items(const std::string &playlist_id)
{
    skip_snapshot(playlist_id);
    snapshots_.erase(user_id_, playlist_id);
    items_cache_.erase(playlist_id);
    if (std::string_view(window_->global<PlaylistView>().get_playlist_id()) != playlist_id)
        return;

    const std::uint64_t generation = ++request_generation_;
    load_items(playlist_id, generation, true);
    fetch_playlist_detail(playlist_id, generation, true);
}

void LibraryController::with_songs(MediaKind kind, const std::string &id,
                                   std::function<void(std::shared_ptr<slint::Model<Song>>)> on_ready)
{
    const auto generation = ++card_songs_generation_;
    if (kind != MediaKind::Playlist && kind != MediaKind::Album && kind != MediaKind::Mix && kind != MediaKind::Artist)
        return;
    if (const auto cached = items_cache_.find(id); kind == MediaKind::Playlist && cached != items_cache_.end()) {
        cached->second.last_used = ++cache_clock_;
        auto model = songs_model(cached->second.songs);
        seed_track_favorites(*model, favorites_);
        on_ready(std::move(model));
        return;
    }
    if (kind == MediaKind::Playlist) {
        const auto known = std::find_if(collection_.playlists.begin(), collection_.playlists.end(),
                                        [&](const auto &playlist) { return playlist.id == id; });
        if (known != collection_.playlists.end() && known->last_modified_at != 0) {
            if (auto saved = snapshots_.load(user_id_, id); saved && saved->modified_at == known->last_modified_at
                && saved->songs.size() == static_cast<std::size_t>(known->number_of_items)) {
                auto model = songs_model(std::move(saved->songs));
                seed_track_favorites(*model, favorites_);
                on_ready(std::move(model));
                return;
            }
        }
    }

    auto is_current = [this, generation] { return generation == card_songs_generation_; };
    fetch_card_songs(kind, id, std::move(is_current), {}, std::make_shared<std::vector<Song>>(),
                     std::move(on_ready));
}

void LibraryController::load_next_queued_album()
{
    auto is_current = [this, generation = album_queue_generation_] { return generation == album_queue_generation_; };
    fetch_card_songs(MediaKind::Album, pending_album_ids_.front(), std::move(is_current), {},
                     std::make_shared<std::vector<Song>>(), [this](auto songs) {
                         window_->global<Player>().invoke_add_songs_to_queue(std::move(songs));
                         pending_album_ids_.pop_front();
                         if (!pending_album_ids_.empty())
                             load_next_queued_album();
                     });
}

void LibraryController::fetch_card_songs(
    MediaKind kind, const std::string &id, std::function<bool()> is_current, std::string cursor,
    std::shared_ptr<std::vector<Song>> accumulated,
    std::function<void(std::shared_ptr<slint::Model<Song>>)> on_ready)
{
    const bool playlist = kind == MediaKind::Playlist || kind == MediaKind::Mix;
    const bool artist = kind == MediaKind::Artist;
    std::string include = "items,items.artists,items.albums,items.albums.coverArt";
    if (playlist)
        include += ",items.thumbnailArt";
    auto params = tidal::item_page_params(std::move(include), std::move(cursor),
                                          playlist ? tidal::ItemIds::playable : tidal::ItemIds::stored);
    if (artist)
        params = {{"collapseBy", "FINGERPRINT"}, {"include", "tracks,tracks.artists,tracks.albums,tracks.albums.coverArt"}};

    client_.get_json<tidal::PlaylistItemsPage>(
        artist ? tidal::routes::artist_tracks(id) : playlist ? tidal::routes::playlist_items(id) : tidal::routes::album_items(id),
        std::move(params), tidal::parse_playlist_items,
        [this, kind, id, is_current, accumulated, on_ready](tidal::PlaylistItemsPage page) {
            if (!is_current())
                return;

            if (kind == MediaKind::Artist && page.tracks.size() > 10)
                page.tracks.resize(10);
            for (const auto &track : page.tracks)
                accumulated->push_back(to_song(track));

            if (kind != MediaKind::Artist && !page.next_cursor.empty()) {
                fetch_card_songs(kind, id, is_current, std::move(page.next_cursor),
                                 accumulated, std::move(on_ready));
                return;
            }

            if (kind == MediaKind::Playlist && accumulated->size() <= max_cached_rows && !items_cache_.contains(id))
                cache_items(id, *accumulated);
            auto model = songs_model(std::move(*accumulated));
            seed_track_favorites(*model, favorites_);
            on_ready(std::move(model));
        },
        [this, playlist, artist, is_current, on_ready](tidal::Error) {
            if (!is_current())
                return;
            auto &messages = window_->global<UiMessages>();
            window_->global<Notifier>().invoke_show(artist ? messages.invoke_could_not_load_top_tracks()
                : playlist ? messages.invoke_could_not_load_playlist()
                : messages.invoke_could_not_load_album(), NotificationSeverity::Error);
            on_ready(std::make_shared<slint::VectorModel<Song>>(std::vector<Song>{}));
        });
}

void LibraryController::load_items(std::string playlist_id, std::uint64_t generation, bool refresh_visible)
{
    deferred_page_ = {};
    playlist_retry_.stop();
    auto &view = window_->global<PlaylistView>();

    validating_snapshot_ = false;
    if (!refresh_visible) {
        if (const auto cached = items_cache_.find(playlist_id); cached != items_cache_.end()) {
            cached->second.last_used = ++cache_clock_;
            current_items_modified_at_ = cached->second.modified_at;
            playlist_songs_ = std::make_shared<PlaylistRows>(cached->second.songs);
            validating_snapshot_ = true;
        } else if (auto saved = snapshots_.load(user_id_, playlist_id)) {
            current_items_modified_at_ = saved->modified_at;
            playlist_songs_ = std::make_shared<PlaylistRows>(std::move(saved->songs));
            if (playlist_songs_->row_count() <= max_cached_rows)
                cache_items(playlist_id, playlist_songs_->rows(), current_items_modified_at_);
            validating_snapshot_ = true;
        }
        if (validating_snapshot_) {
            seed_track_favorites(*playlist_songs_, favorites_);
            publish_playlist_songs();
            view.set_total_tracks(static_cast<int>(playlist_songs_->row_count()));
            view.set_loading(false);
            view.set_complete(true);
            return;
        }
    }

    auto incoming = std::make_shared<PlaylistRows>();
    if (!refresh_visible || !playlist_songs_) {
        playlist_songs_ = incoming;
        publish_playlist_songs();
        view.set_loading(true);
    }
    view.set_complete(false);
    fetch_page(playlist_id, generation, {}, incoming);
}

void LibraryController::publish_playlist_songs()
{
    auto &view = window_->global<PlaylistView>();
    visible_cover_requests_.clear();
    playlist_sorted_.reset();
    if (playlist_sort_->active && playlist_sort_->column != SongSort::None) {
        playlist_sorted_ = std::make_shared<slint::SortModel<Song>>(playlist_songs_, song_comparator(playlist_sort_));
        view.set_songs(playlist_sorted_);
    } else {
        view.set_songs(playlist_songs_);
    }
    view.set_cover_revision(view.get_cover_revision() + 1);
    view.set_sort_column(playlist_sort_->column);
    view.set_sort_ascending(playlist_sort_->ascending);
}

void LibraryController::fetch_page(std::string playlist_id, std::uint64_t generation,
                                   std::string cursor,
                                   std::shared_ptr<PlaylistRows> model, bool can_retry)
{
    if (window_->global<Navigation>().get_page() != NavPage::Playlist) {
        deferred_page_ = [this, playlist_id, generation, cursor, model, can_retry] {
            fetch_page(playlist_id, generation, cursor, model, can_retry);
        };
        return;
    }
    auto params = tidal::item_page_params("items,items.artists,items.albums,items.albums.coverArt,items.thumbnailArt",
                                          cursor, tidal::ItemIds::playable);

    client_.get_json<tidal::PlaylistItemsPage>(
        tidal::routes::playlist_items(playlist_id), std::move(params), tidal::parse_playlist_items,
        [this, playlist_id, generation, model](tidal::PlaylistItemsPage page) {
            if (generation != request_generation_)
                return;

            const std::size_t first_row = model->row_count();
            const bool more_pages = !page.next_cursor.empty();
            if (more_pages)
                fetch_page(playlist_id, generation, std::move(page.next_cursor), model);
            std::vector<Song> batch;
            batch.reserve(page.tracks.size());
            for (const auto &track : page.tracks) {
                Song song = to_song(track);
                song.order = static_cast<int>(first_row + batch.size());

                const auto kind = track.is_video ? tidal::fav_kind::video : tidal::fav_kind::track;
                song.is_favorite = favorites_.is_favorite(kind, std::to_string(track.id));
                batch.push_back(std::move(song));
            }
            model->append(std::move(batch));

            auto &view = window_->global<PlaylistView>();
            view.set_loading(false);

            if (more_pages)
                return;

            if (model != playlist_songs_) {
                seed_track_favorites(*model, favorites_);
                playlist_songs_ = model;
                publish_playlist_songs();
            }
            view.set_total_tracks(static_cast<int>(model->row_count()));
            view.set_complete(true);
            snapshots_.save(user_id_, playlist_id, current_items_modified_at_.value_or(0), model->rows());
            if (model->row_count() <= max_cached_rows)
                cache_items(playlist_id, model->rows(), current_items_modified_at_);
        },
        [this, playlist_id, generation, cursor, model, can_retry](tidal::Error error) {
            if (generation != request_generation_)
                return;
            if (can_retry && error.status == 429 && error.retry_in.count() > 0) {
                playlist_retry_.start(slint::TimerMode::SingleShot, error.retry_in,
                                      [this, playlist_id, generation, cursor, model] {
                    if (generation == request_generation_)
                        fetch_page(playlist_id, generation, cursor, model, false);
                });
                return;
            }

            auto &view = window_->global<PlaylistView>();
            view.set_loading(false);
            const auto message = ui_error(window_, error.message, window_->global<UiMessages>().invoke_could_not_load_playlist());
            if (model != playlist_songs_ || model->row_count() > 0) {
                deferred_page_ = [this, playlist_id, generation, cursor, model] {
                    fetch_page(playlist_id, generation, cursor, model);
                };
                if (window_->global<Navigation>().get_page() == NavPage::Playlist)
                    window_->global<Notifier>().invoke_show(message, NotificationSeverity::Error);
                return;
            }

            view.set_error(message);
        });
}

void LibraryController::cache_items(const std::string &playlist_id, std::vector<Song> songs,
                                    std::optional<std::int64_t> modified_at)
{
    for (auto &song : songs)
        song.cover = {};
    items_cache_.insert_or_assign(playlist_id,
                                  CachedItems{std::move(songs), modified_at, ++cache_clock_});
    std::size_t total_rows = 0;
    for (const auto &[id, cached] : items_cache_)
        total_rows += cached.songs.size();

    while (items_cache_.size() > max_cached_playlists || total_rows > max_cached_rows) {
        const auto oldest = std::min_element(
            items_cache_.begin(), items_cache_.end(),
            [](const auto &left, const auto &right) {
                return left.second.last_used < right.second.last_used;
            });
        total_rows -= oldest->second.songs.size();
        items_cache_.erase(oldest);
    }
}

void LibraryController::load_visible_covers()
{
    auto requests = std::exchange(visible_cover_requests_, {});
    if (!playlist_songs_ || window_->global<Navigation>().get_page() != NavPage::Playlist)
        return;
    for (const auto &[index, url] : requests) {
        const auto row = playlist_songs_->row_data(index);
        if (!row || row->cover.size().width || std::string_view(row->track.cover_url) != url)
            continue;
        covers_.when_ready(url, [weak = std::weak_ptr{playlist_songs_}, index, url](slint::Image image) {
            if (const auto rows = weak.lock()) {
                if (auto row = rows->row_data(index); row && !row->cover.size().width && std::string_view(row->track.cover_url) == url) {
                    row->cover = std::move(image);
                    rows->set_row_data(index, *row);
                }
            }
        });
    }
}

void LibraryController::clear()
{
    deferred_page_ = {};
    playlist_retry_.stop();
    cover_timer_.stop();
    visible_cover_requests_.clear();
    ++request_generation_;
    ++library_generation_;
    ++card_songs_generation_;
    ++album_queue_generation_;
    pending_album_ids_.clear();
    items_cache_.clear();
    snapshot_timer_.stop();
    missing_snapshots_.clear();
    snapshot_load_.reset();
    snapshot_request_running_ = false;
    identifying_user_ = false;
    pending_playlist_open_ = {};
    validating_snapshot_ = false;
    current_items_modified_at_.reset();
    collection_ = {};
    playlist_refs_.reset();
    folder_refs_.reset();
    reset_picker_playlists();
    user_id_.clear();
    account_details_requested_ = false;
    pending_sorts_.clear();
    current_owner_id_.clear();
    current_collaborator_ids_.clear();
    *playlist_sort_ = SongSortState{collator_};
    playlist_songs_.reset();
    playlist_sorted_.reset();

    auto &library = window_->global<Library>();
    library.set_user_id(slint::SharedString{});
    library.set_account_name(slint::SharedString{});
    library.set_account_picture(slint::Image{});
    library.set_account_plan(slint::SharedString{});
    library.set_playlists(
        std::make_shared<slint::VectorModel<PlaylistRef>>(std::vector<PlaylistRef>{}));
    library.set_folders(
        std::make_shared<slint::VectorModel<FolderRef>>(std::vector<FolderRef>{}));
    library.set_loading(false);
    library.set_error(slint::SharedString{});

    auto &view = window_->global<PlaylistView>();
    view.invoke_clear();
    view.set_sort_column(SongSort::None);
    view.set_sort_ascending(true);
}

slint::Image LibraryController::playlist_cover(const std::string &playlist_id) const
{
    const auto found = std::find_if(collection_.playlists.begin(), collection_.playlists.end(),
                                    [&](const tidal::Playlist &playlist) { return playlist.id == playlist_id; });
    if (found == collection_.playlists.end())
        return slint::Image{};
    return covers_.get(tidal::cover_url(found->cover, 160));
}

void LibraryController::update_playlist(const tidal::Playlist &playlist)
{
    auto &view = window_->global<PlaylistView>();
    if (std::string_view(view.get_playlist_id()) == playlist.id) {
        view.set_title(slint::SharedString{playlist.title});
        view.set_description(slint::SharedString{playlist.description});
        view.set_is_public(playlist.access_type == "PUBLIC");
    }
    refresh();
}

void LibraryController::set_track_favorite(int track_id, bool favorite)
{
    if (playlist_songs_)
        apply_track_favorite(*playlist_songs_, track_id, favorite);
}

void LibraryController::set_video_favorite(int track_id, bool favorite)
{
    if (playlist_songs_)
        apply_track_favorite(*playlist_songs_, track_id, favorite, true);
}

void LibraryController::set_playlist_favorite(const std::string &playlist_id, bool favorite)
{
    auto &view = window_->global<PlaylistView>();
    if (std::string_view{view.get_playlist_id()} == playlist_id)
        view.set_is_favorite(favorite);
}

void LibraryController::refresh_favorites(tidal::fav_kind kind)
{
    if (kind == tidal::fav_kind::playlist) {
        auto &view = window_->global<PlaylistView>();
        const auto playlist_id = view.get_playlist_id();
        if (!playlist_id.empty())
            view.set_is_favorite(favorites_.is_favorite(kind, playlist_id));
    } else if (playlist_songs_) {
        seed_track_favorites(*playlist_songs_, favorites_, kind);
    }
}

void LibraryController::restore_sort(const std::string &playlist)
{
    const auto &sorts = settings_.get().playlist_sorts;
    const auto found = sorts.find({user_id_, playlist});
    auto preference = found == sorts.end() ? PlaylistSortPreference{} : found->second;
    if (const auto pending = pending_sorts_.find(playlist); user_id_.empty() && pending != pending_sorts_.end())
        preference = pending->second;
    playlist_sort_->column = static_cast<SongSort>(preference.column);
    playlist_sort_->ascending = preference.ascending;
}

void LibraryController::sort_tracks(SongSort column, bool ascending)
{
    playlist_sort_->column = column;
    playlist_sort_->ascending = ascending;
    const std::string playlist{window_->global<PlaylistView>().get_playlist_id()};
    const PlaylistSortPreference preference{int(column), ascending};
    if (user_id_.empty())
        pending_sorts_[playlist] = preference;
    else
        settings_.set_playlist_sort(user_id_, playlist, preference);

    auto &view = window_->global<PlaylistView>();
    view.set_sort_column(column);
    view.set_sort_ascending(ascending);

    if (playlist_sorted_ && column == SongSort::None)
        publish_playlist_songs();
    else if (playlist_sorted_)
        playlist_sorted_->reset();
    else if (playlist_songs_ && playlist_sort_->active && column != SongSort::None)
        publish_playlist_songs();
}

} // namespace slidal
