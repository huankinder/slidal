#include "personal_mixes_loader.h"

#include "controllers/song_rows.h"
#include "core/tidal/routes.h"

#include <algorithm>
#include <utility>

namespace slidal
{

namespace
{

constexpr int k_cover_size = 160;

MediaCardRef mix_card(const tidal::Playlist &mix)
{
    MediaCardRef ref;
    ref.id = slint::SharedString{mix.id};
    ref.title = slint::SharedString{mix.title};
    ref.subtitle = slint::SharedString{mix.description};
    ref.kind = MediaKind::Mix;
    return ref;
}

} // namespace

PersonalMixesLoader::PersonalMixesLoader(tidal::TidalClient &client, CoverLoader &covers)
    : client_(client), covers_(covers)
{
}

void PersonalMixesLoader::load(std::function<void()> on_ready)
{
    if (modules_) {
        on_ready();
        return;
    }

    auto fetch = std::make_shared<Fetch>();
    fetch->generation = ++generation_;
    fetch->on_ready = std::move(on_ready);
    fetch_mix_ids(fetch);
}

void PersonalMixesLoader::clear()
{
    ++generation_;
    daily_ids_.clear();
    fresh_ids_.clear();
    mixes_.clear();
    modules_.reset();
}

std::shared_ptr<slint::Model<HomeModuleRef>> PersonalMixesLoader::modules() const
{
    return modules_;
}

void PersonalMixesLoader::fetch_mix_ids(const std::shared_ptr<Fetch> &fetch)
{
    fetch->pending = 3;
    const std::array<std::pair<tidal::Route (*)(), std::vector<std::string> *>, 3> sources = {
        {{&tidal::routes::user_daily_mixes, &daily_ids_},
         {&tidal::routes::user_discovery_mixes, &fresh_ids_},
         {&tidal::routes::user_new_release_mixes, &fresh_ids_}}};

    for (const auto &[route, sink] : sources) {
        client_.get_json<std::vector<std::string>>(
            route(), {}, tidal::parse_playlist_ids,
            [this, fetch, sink](std::vector<std::string> ids) {
                if (fetch->generation != generation_)
                    return;
                for (auto &id : ids)
                    if (std::find(sink->begin(), sink->end(), id) == sink->end())
                        sink->push_back(std::move(id));
                settle(fetch);
            },
            [this, fetch](tidal::Error) {
                if (fetch->generation != generation_)
                    return;
                fetch->id_lists_failed = true;
                settle(fetch);
            });
    }
}

void PersonalMixesLoader::hydrate_mixes(const std::shared_ptr<Fetch> &fetch,
                                        std::vector<std::string> ids)
{
    if (ids.empty()) {
        settle(fetch);
        return;
    }

    fetch->pending = ids.size();
    for (auto &id : ids) {
        tidal::Params params{{"include", "coverArt"}};
        client_.get_json<tidal::Playlist>(
            tidal::routes::playlist(id), std::move(params), tidal::parse_playlist_detail,
            [this, fetch](tidal::Playlist playlist) {
                if (fetch->generation != generation_)
                    return;
                if (playlist.playlist_type == "MIX")
                    mixes_.push_back(std::move(playlist));
                settle(fetch);
            },
            [this, fetch](tidal::Error) {
                if (fetch->generation != generation_)
                    return;
                settle(fetch);
            });
    }
}

void PersonalMixesLoader::settle(const std::shared_ptr<Fetch> &fetch)
{
    if (fetch->pending > 0)
        --fetch->pending;
    if (fetch->pending > 0)
        return;

    if (!fetch->hydrating) {
        fetch->hydrating = true;

        std::vector<std::string> ids = daily_ids_;
        for (const auto &id : fresh_ids_)
            if (std::find(ids.begin(), ids.end(), id) == ids.end())
                ids.push_back(id);
        hydrate_mixes(fetch, std::move(ids));
        return;
    }

    // A failed id request usually means no session yet: leave modules_ unset so
    // the next home open retries instead of caching an empty result.
    if (!fetch->id_lists_failed)
        build_modules();
    if (fetch->on_ready)
        fetch->on_ready();
}

void PersonalMixesLoader::build_modules()
{
    std::vector<MediaCardRef> cards;
    std::vector<std::string> cover_urls;
    for (const auto *ids : {&fresh_ids_, &daily_ids_}) {
        for (const auto &id : *ids) {
            const auto mix = std::find_if(mixes_.begin(), mixes_.end(),
                                          [&](const tidal::Playlist &p) { return p.id == id; });
            if (mix == mixes_.end())
                continue;
            cards.push_back(mix_card(*mix));
            cover_urls.push_back(tidal::cover_url(mix->cover, k_cover_size));
        }
    }
    if (cards.empty()) {
        modules_ = std::make_shared<slint::VectorModel<HomeModuleRef>>(
            std::vector<HomeModuleRef>{});
        return;
    }

    HomeModuleRef row;
    row.custom_mixes = true;
    row.title_only = std::none_of(cards.begin(), cards.end(),
        [](const MediaCardRef &card) { return !card.subtitle.empty(); });
    row.cards = std::make_shared<slint::VectorModel<MediaCardRef>>(std::move(cards));
    auto card_model = std::static_pointer_cast<slint::VectorModel<MediaCardRef>>(row.cards);
    for (std::size_t c = 0; c < card_model->row_count(); ++c) {
        const std::string &url = cover_urls[c];
        if (url.empty())
            continue;

        if (const slint::Image cached = covers_.get(url); cached.size().width > 0) {
            MediaCardRef card = card_model->row_data(c).value();
            card.cover = cached;
            card_model->set_row_data(c, card);
            continue;
        }

        covers_.when_ready(url,
                           [card_model, c](slint::Image image) {
                               MediaCardRef card = card_model->row_data(c).value();
                               card.cover = std::move(image);
                               card_model->set_row_data(c, card);
                           });
    }

    modules_ = std::make_shared<slint::VectorModel<HomeModuleRef>>(
        std::vector<HomeModuleRef>{std::move(row)});
}

} // namespace slidal
