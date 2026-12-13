#include "dynamic_feed_loader.h"

#include "controllers/card_rows.h"
#include "controllers/song_rows.h"
#include "core/tidal/routes.h"

#include <algorithm>
#include <cstddef>
#include <random>
#include <string>
#include <utility>

namespace slidal
{

namespace
{

constexpr std::string_view k_free_page_type = "HOME_FREE";
constexpr int k_row_cover_size = 80;

// Keep the page include free of modules.items.albums: hydrating album resources
// costs ~600ms of server time per request. Track covers arrive via per-module
// fetches for the few modules that contain tracks.
constexpr std::string_view k_page_include =
    "modules.items,modules.items.coverArt,modules.items.artists,modules.items.profileArt";

constexpr std::string_view k_module_include =
    "items.coverArt,items.artists,items.albums,items.albums.coverArt,items.profileArt";

enum class CoverTarget { card,
                         entry,
                         track };

struct PendingCover {
    std::size_t module{0};
    std::size_t index{0};
    CoverTarget target{CoverTarget::card};
    std::string url;
};

std::string joined_artists(const std::vector<tidal::TrackArtist> &artists)
{
    std::string names;
    for (const auto &artist : artists) {
        if (artist.name.empty())
            continue;
        if (!names.empty())
            names += ", ";
        names += artist.name;
    }
    return names;
}

std::string track_title(const tidal::Track &track)
{
    return track.version.empty() ? track.title : track.title + " (" + track.version + ")";
}

std::string session_refresh_seed()
{
    static const unsigned seed = std::random_device{}();
    return std::to_string(seed);
}

void patch_cover(slint::VectorModel<HomeModuleRef> &model, const PendingCover &task,
                 slint::Image image)
{
    if (task.module >= model.row_count())
        return;

    HomeModuleRef module = model.row_data(task.module).value();

    if (task.target == CoverTarget::card) {
        auto cards = std::static_pointer_cast<slint::VectorModel<MediaCardRef>>(module.cards);
        if (!cards || task.index >= cards->row_count())
            return;
        MediaCardRef card = cards->row_data(task.index).value();
        card.cover = std::move(image);
        cards->set_row_data(task.index, card);
    } else if (task.target == CoverTarget::entry) {
        auto entries = std::static_pointer_cast<slint::VectorModel<HomeRowRef>>(module.rows);
        if (!entries || task.index >= entries->row_count())
            return;
        HomeRowRef entry = entries->row_data(task.index).value();
        entry.cover = std::move(image);
        entries->set_row_data(task.index, entry);
    } else {
        auto tracks = std::static_pointer_cast<slint::VectorModel<Song>>(module.tracks);
        if (!tracks || task.index >= tracks->row_count())
            return;
        Song song = tracks->row_data(task.index).value();
        song.cover = std::move(image);
        tracks->set_row_data(task.index, song);
    }

    model.set_row_data(task.module, module);
}

} // namespace

DynamicFeedLoader::DynamicFeedLoader(tidal::TidalClient &client, CoverLoader &covers,
                                     std::string page_type)
    : client_(client), covers_(covers), page_type_(std::move(page_type)),
      refresh_seed_(session_refresh_seed())
{
}

void DynamicFeedLoader::load(ModulesReady on_ready, Failed on_error, bool more)
{
    if (!more && cached_) {
        on_ready(cached_);
        return;
    }
    if (busy_ || (more && !has_more()))
        return;

    busy_ = true;
    auto load = std::make_shared<Load>();
    load->generation = generation_;
    load->on_ready = std::move(on_ready);
    load->on_error = std::move(on_error);
    auto failed = [this, load](tidal::Error error) {
        if (load->generation != generation_)
            return;
        busy_ = false;
        load->on_error(std::move(error));
    };

    auto params = client_.desktop_params();
    params.emplace_back("refreshSeed", refresh_seed_);
    params.emplace_back("include", std::string{k_page_include});
    if (more) {
        params.emplace_back("page[cursor]", next_cursor_);
        client_.get_json<tidal::DynamicModulesPage>(
            tidal::routes::dynamic_page_modules(page_id_), std::move(params), tidal::parse_dynamic_modules_page,
            [this, load](tidal::DynamicModulesPage page) {
                if (load->generation == generation_)
                    accept_page(load, std::move(page.modules), std::move(page.next_cursor));
            },
            std::move(failed));
        return;
    }

    params.emplace_back("filter[pageType]", page_type_);
    if (page_type_ != k_free_page_type)
        params.emplace_back("filter[subject]", "users:me");
    client_.get_json<tidal::DynamicPage>(
        tidal::routes::dynamic_pages(), std::move(params), tidal::parse_dynamic_page,
        [this, load](tidal::DynamicPage page) {
            if (load->generation != generation_)
                return;
            page_id_ = std::move(page.id);
            accept_page(load, std::move(page.modules), std::move(page.next_cursor));
        },
        std::move(failed));
}

void DynamicFeedLoader::clear()
{
    ++generation_;
    busy_ = false;
    page_id_.clear();
    next_cursor_.clear();
    cursors_.clear();
    module_ids_.clear();
    cached_.reset();
}

void DynamicFeedLoader::accept_page(const std::shared_ptr<Load> &load,
                                    std::vector<tidal::DynamicModule> modules, std::string cursor)
{
    next_cursor_ = !cursor.empty() && cursors_.insert(cursor).second ? std::move(cursor) : std::string{};
    for (auto &module : modules) {
        if (module.id.empty() || module.title == "Uploads for purchase" ||
            (module.layout != tidal::DynamicLayout::grid && module.layout != tidal::DynamicLayout::list) ||
            !module_ids_.insert(module.id).second)
            continue;
        if (module.items.empty() || std::ranges::any_of(module.items, &tidal::DynamicItem::is_track))
            load->missing.push_back(load->modules.size());
        load->modules.push_back(std::move(module));
    }

    if (!cached_ && !load->missing.empty())
        load->on_ready(build_modules(*load));
    fetch_missing_items(load);
}

void DynamicFeedLoader::fetch_missing_items(const std::shared_ptr<Load> &load)
{
    // Limit simultaneous detail requests even when every shelf contains tracks.
    constexpr std::size_t concurrency = 3;
    while (load->pending < concurrency && load->next_missing < load->missing.size()) {
        const auto index = load->missing[load->next_missing++];
        ++load->pending;
        auto params = client_.desktop_params();
        params.emplace_back("include", std::string{k_module_include});
        params.emplace_back("refreshSeed", refresh_seed_);
        client_.get_json<tidal::DynamicModule>(
            tidal::routes::dynamic_module(load->modules[index].id), std::move(params),
            tidal::parse_dynamic_module,
            [this, load, index](tidal::DynamicModule module) {
                if (load->generation != generation_)
                    return;
                auto &existing = load->modules[index];
                if (!module.items.empty()) {
                    existing.items = std::move(module.items);
                    existing.items_next_cursor = std::move(module.items_next_cursor);
                }
                --load->pending;
                fetch_missing_items(load);
            },
            [this, load](tidal::Error) {
                if (load->generation != generation_)
                    return;
                --load->pending;
                fetch_missing_items(load);
            });
    }
    if (load->pending)
        return;

    auto page = build_modules(*load);
    if (!cached_) {
        cached_ = std::move(page);
    } else {
        for (std::size_t i = 0; i < page->row_count(); ++i)
            cached_->push_back(page->row_data(i).value());
    }
    busy_ = false;
    load->on_ready(cached_);
}

std::shared_ptr<slint::VectorModel<HomeModuleRef>>
DynamicFeedLoader::build_modules(const Load &load)
{
    const std::vector<tidal::DynamicModule> &modules = load.modules;
    std::vector<HomeModuleRef> published;
    std::vector<PendingCover> pending;

    for (const auto &module : modules) {
        const bool grid = module.layout == tidal::DynamicLayout::grid;
        const bool list = module.layout == tidal::DynamicLayout::list;
        if ((!grid && !list) || module.items.empty())
            continue;

        const bool has_tracks =
            std::any_of(module.items.begin(), module.items.end(),
                        [](const tidal::DynamicItem &item) { return item.is_track; });

        // A module holding tracks cannot be an artwork rail: tracks have no tile to open,
        // so render the whole module in server order instead.
        const bool as_list = list || has_tracks;

        std::vector<MediaCardRef> cards;
        std::vector<HomeRowRef> entries;
        std::vector<Song> tracks;
        std::vector<PendingCover> local_pending;

        for (const auto &item : module.items) {
            if (item.is_track) {
                HomeRowRef entry;
                entry.kind = MediaKind::Track;
                entry.id = slint::SharedString{std::to_string(item.track.id)};
                entry.title = slint::SharedString{track_title(item.track)};
                entry.subtitle = slint::SharedString{joined_artists(item.track.artists)};
                entry.duration = item.track.duration;
                entry.track_index = static_cast<int>(tracks.size());
                entry.song = to_song(item.track);

                const std::string url = tidal::cover_url(item.track.cover, k_row_cover_size);
                MediaCardRef card{};
                card.id = entry.id;
                card.kind = entry.kind;
                card.title = entry.title;
                card.subtitle = entry.subtitle;
                card.duration = entry.duration;
                card.is_explicit = entry.song.track.is_explicit;
                local_pending.push_back({0, cards.size(), CoverTarget::card, url});
                cards.push_back(std::move(card));
                local_pending.push_back({0, entries.size(), CoverTarget::entry, url});
                local_pending.push_back({0, tracks.size(), CoverTarget::track, url});

                tracks.push_back(entry.song);
                entries.push_back(std::move(entry));
                continue;
            }

            if (as_list) {
                HomeRowRef entry;
                entry.kind = to_media_kind(item.card.kind);
                entry.id = slint::SharedString{item.card.id};
                entry.title = slint::SharedString{item.card.title};
                entry.subtitle = slint::SharedString{item.card.subtitle};
                entry.duration = item.card.duration;
                entry.track_index = 0;

                const auto url = tidal::cover_url(item.card.cover, k_row_cover_size);
                local_pending.push_back({0, entries.size(), CoverTarget::entry, url});
                local_pending.push_back({0, cards.size(), CoverTarget::card, url});
                cards.push_back(to_card_ref(item.card));
                entries.push_back(std::move(entry));
                continue;
            }

            local_pending.push_back({0, cards.size(), CoverTarget::card,
                                     tidal::cover_url(item.card.cover, k_card_cover_size)});
            cards.push_back(to_card_ref(item.card));
        }

        if (cards.empty() && entries.empty())
            continue;

        const std::size_t module_index = published.size();
        for (auto &cover : local_pending)
            pending.push_back({module_index, cover.index, cover.target, std::move(cover.url)});

        HomeModuleRef row;
        row.module_id = slint::SharedString{module.id};
        row.next_cursor = slint::SharedString{module.items_next_cursor};
        row.refresh_seed = slint::SharedString{refresh_seed_};
        row.title_only = !cards.empty() && std::none_of(cards.begin(), cards.end(),
            [](const MediaCardRef &card) { return !card.subtitle.empty(); });
        row.title = slint::SharedString{module.title};
        row.layout = as_list ? ModuleLayout::List : ModuleLayout::Grid;
        row.cards = std::make_shared<slint::VectorModel<MediaCardRef>>(std::move(cards));
        row.rows = std::make_shared<slint::VectorModel<HomeRowRef>>(std::move(entries));
        row.tracks = std::make_shared<slint::VectorModel<Song>>(std::move(tracks));
        published.push_back(std::move(row));
    }

    auto model = std::make_shared<slint::VectorModel<HomeModuleRef>>(std::move(published));

    for (const auto &cover : pending) {
        if (cover.url.empty())
            continue;

        if (const slint::Image cached = covers_.get(cover.url); cached.size().width > 0) {
            patch_cover(*model, cover, cached);
            continue;
        }

        covers_.when_ready(cover.url,
                           [this, model, cover, generation = load.generation](slint::Image image) {
                               if (generation != generation_)
                                   return;
                               patch_cover(*model, cover, std::move(image));
                           });
    }

    return model;
}

} // namespace slidal
