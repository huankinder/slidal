#include "home_controller.h"

#include "controllers/card_rows.h"
#include "controllers/song_rows.h"

#include <chrono>
#include <format>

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

HomeController::HomeController(tidal::TidalClient &client, CoverLoader &covers, slint::ComponentHandle<AppWindow> window)
    : client_(client), covers_(covers), window_(std::move(window)),
      fallback_(client, covers, window_, "HOME_STATIC", NavPage::Music), mixes_(client, covers)
{
    window_->global<HomeView>().on_load_more([this] { load_more(); });
}

void HomeController::identify(std::string_view user, std::string_view country)
{
    identified_ = true;
    user_ = user;
    country_ = country;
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
    const auto &view = window_->global<HomeView>();
    view.set_has_more(false);
    view.set_loading_more(false);
    view.set_load_failed(false);
    if (sign_out) {
        identified_ = false;
        user_.clear();
        country_.clear();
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
    if (!identified_ || fallback_active_ || view.get_loading_more() || (!shelves_.empty() && cursor_.empty()))
        return;
    if (country_.empty()) {
        fallback();
        return;
    }
    view.set_load_failed(false);
    view.set_loading_more(true);
    auto query = params();
    query.emplace_back("timeOffset", time_offset());
    if (!cursor_.empty())
        query.emplace_back("cursor", cursor_);
    client_.get_json<tidal::HomeFeed>(
        tidal::home_route(), std::move(query), tidal::parse_home_feed,
        [this, generation = generation_](tidal::HomeFeed page) {
            if (generation != generation_)
                return;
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
            const auto &view = window_->global<HomeView>();
            view.set_has_more(!cursor_.empty());
            view.set_loading_more(false);
        },
        [this, generation = generation_](tidal::Error) {
            if (generation != generation_)
                return;
            if (shelves_.empty()) {
                fallback();
                return;
            }
            const auto &view = window_->global<HomeView>();
            view.set_load_failed(true);
            view.set_loading_more(false);
        });
}

void HomeController::publish()
{
    std::vector<HomeModuleRef> rows;
    for (auto &shelf : shelves_) {
        if (shelf.data.category == "UPLOADS_FOR_PURCHASE")
            continue;
        if (!shelf.row)
            shelf.row = build_row(shelf.data);
        rows.push_back(*shelf.row);
    }
    const auto &view = window_->global<HomeView>();
    view.set_modules(std::make_shared<slint::VectorModel<HomeModuleRef>>(std::move(rows)));
    view.set_loading(false);
    view.set_error({});
}

HomeModuleRef HomeController::build_row(const tidal::HomeSection &section)
{
    HomeModuleRef row{};
    row.module_id = slint::SharedString{section.id};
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
        card.cover = covers_.get(url);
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
        covers_.when_ready(url, [index, cards = std::weak_ptr{cards}, entries = std::weak_ptr{entries},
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
