#include "activity_controller.h"

#include "controllers/song_rows.h"
#include "core/tidal/json_api.h"

#include <algorithm>
#include <chrono>
#include <format>

namespace slidal
{
void ActivityController::clear()
{
    ++generation_;
    surfaces_ = {};
    entries_.clear();
    marking_seen_ = false;
    mark_seen_failed_ = false;
    started_ = false;
    const auto &view = window_->global<ActivityView>();
    view.set_filter(ActivityFilter::All);
    view.set_unread_only(false);
    publish();
    status();
}

void ActivityController::open()
{
    if (marking_seen_ || surfaces_[0].busy || surfaces_[1].busy)
        return;
    surfaces_ = {};
    started_ = true;
    mark_seen_failed_ = false;
    load(false);
    load(true);
}

void ActivityController::mark_all_seen()
{
    if (!window_->global<ActivityView>().get_can_mark_all_seen())
        return;

    marking_seen_ = true;
    mark_seen_failed_ = false;
    status();
    const auto generation = generation_;
    tidal::mark_activity_seen(client_, surfaces_[0].seen_through_token, surfaces_[1].seen_through_token,
        [this, generation] {
            if (generation != generation_)
                return;
            marking_seen_ = false;
            open();
        },
        [this, generation](const tidal::Error &) {
            if (generation != generation_)
                return;
            marking_seen_ = false;
            mark_seen_failed_ = true;
            status();
        });
}

void ActivityController::load(bool inbox)
{
    auto &surface = surfaces_[inbox];
    surface.busy = true;
    status();
    const auto generation = generation_;
    tidal::fetch_activity_page(client_, inbox, surface.cursor,
        [this, inbox, generation](tidal::ActivityPageData page) {
            if (generation != generation_)
                return;
            auto &state = surfaces_[inbox];
            if (state.cursor.empty())
                state.seen_through_token = std::move(page.seen_through_token);
            for (auto &item : page.items) {
                state.seen.insert(item.id);
                entries_.insert_or_assign(item.id, std::move(item));
            }
            if (page.cursor.empty()) {
                std::erase_if(entries_, [&](const auto &entry) {
                    return entry.second.inbox == inbox && !state.seen.contains(entry.first);
                });
            }
            publish();
            if (!page.cursor.empty() && state.visited.insert(page.cursor).second) {
                state.cursor = std::move(page.cursor);
                load(inbox);
                return;
            }
            state.busy = false;
            state.complete = page.cursor.empty();
            status();
        },
        [this, inbox, generation](const tidal::Error &) {
            if (generation == generation_) {
                surfaces_[inbox].busy = false;
                status();
            }
        });
}

void ActivityController::status()
{
    const auto &view = window_->global<ActivityView>();
    bool loading = surfaces_[0].busy || surfaces_[1].busy;
    view.set_loading(loading);
    view.set_can_mark_all_seen(!loading && !marking_seen_ &&
        std::ranges::all_of(surfaces_, [](const auto &surface) {
            return surface.complete && !surface.seen_through_token.empty();
        }) && std::ranges::any_of(entries_, [](const auto &entry) { return entry.second.unread; }));
    view.set_marking_seen(marking_seen_);
    view.set_mark_seen_failed(mark_seen_failed_);
    view.set_releases_failed(started_ && !loading && !surfaces_[0].complete);
    view.set_mixes_failed(started_ && !loading && !surfaces_[1].complete);
}

void ActivityController::publish()
{
    std::vector<const tidal::FeedActivity *> sorted;
    for (auto &[id, entry] : entries_)
        sorted.push_back(&entry);
    std::stable_sort(sorted.begin(), sorted.end(), [](auto a, auto b) { return a->timestamp > b->timestamp; });
    const auto revision = ++revision_;
    size_t index = 0;
    const auto today = std::chrono::floor<std::chrono::days>(local_time_or_utc(
        std::chrono::floor<std::chrono::seconds>(std::chrono::system_clock::now())));
    for (auto entry : sorted) {
        ActivityRow row;
        row.id = slint::SharedString{entry->id};
        row.title = slint::SharedString{entry->title};
        row.description = slint::SharedString{entry->description};
        row.album_type = slint::SharedString{entry->album_type};
        std::string names;
        std::vector<ArtistRef> credits;
        for (const auto &artist : entry->artists) {
            if (artist.name.empty())
                continue;
            if (!names.empty())
                names += ", ";
            names += artist.name;
            credits.push_back(to_artist_ref(artist));
        }
        row.artists = slint::SharedString{names};
        row.credits = std::make_shared<slint::VectorModel<ArtistRef>>(std::move(credits));
        row.is_explicit = entry->is_explicit;
        row.target = slint::SharedString{entry->target};
        row.unread = entry->unread;
        row.mix = entry->mix;
        const auto time = std::chrono::sys_seconds{std::chrono::seconds{entry->timestamp}};
        const auto day = std::chrono::floor<std::chrono::days>(local_time_or_utc(time));
        const std::chrono::year_month_day date{day};
        row.day = slint::SharedString{format_ymd(date)};
        row.short_day = slint::SharedString{std::format("{:%b} {}", date, static_cast<unsigned>(date.day()))};
        row.age_days = static_cast<int>((today - day).count());
        row.month = slint::SharedString{std::format("{:%B %Y}", date)};
        row.cover = covers_.get(entry->artwork);
        if (index == rows_->row_count())
            rows_->push_back(row);
        else if (rows_->row_data(index).value() != row)
            rows_->set_row_data(index, row);
        if (!row.cover.size().width && !entry->artwork.empty())
            covers_.when_ready(entry->artwork, [this, revision, index](slint::Image cover) {
                if (revision != revision_)
                    return;
                auto value = rows_->row_data(index).value();
                value.cover = std::move(cover);
                rows_->set_row_data(index, value);
            });
        ++index;
    }
    while (rows_->row_count() > sorted.size())
        rows_->erase(rows_->row_count() - 1);
    window_->global<ActivityView>().set_revision(static_cast<int>(revision));
}
}
