#include "credits_controller.h"

#include <algorithm>
#include <iterator>
#include <map>

namespace slidal
{

CreditsController::CreditsController(tidal::TidalClient &client, slint::ComponentHandle<AppWindow> window)
    : client_(client), window_(std::move(window))
{
}

void CreditsController::open(bool album, std::string id, std::string_view title)
{
    close();
    auto &view = window_->global<CreditsView>();
    view.set_title(slint::SharedString{title});
    view.set_is_album(album);
    view.set_error("");
    view.set_loading(true);
    sections_ = std::make_shared<slint::VectorModel<CreditSection>>();
    view.set_sections(sections_);

    if (album) {
        pending_.push_back({std::move(id), {}, std::nullopt});
    } else {
        tracks_.emplace_back();
        pending_.push_back({std::move(id), {}, 0});
    }

    window_->global<Navigation>().set_page(NavPage::Credits);
    load_next();
}

void CreditsController::close()
{
    ++generation_;
    pending_.clear();
    failed_.clear();
    tracks_.clear();
    if (sections_) {
        window_->global<CreditsView>().set_sections({});
        sections_.reset();
    }
}

void CreditsController::retry()
{
    if (failed_.empty() || window_->global<CreditsView>().get_loading())
        return;

    pending_.swap(failed_);
    auto &view = window_->global<CreditsView>();
    view.set_error("");
    view.set_loading(true);
    load_next();
}

void CreditsController::load_next()
{
    if (pending_.empty()) {
        auto &view = window_->global<CreditsView>();
        view.set_loading(false);
        if (!failed_.empty())
            view.set_error(window_->global<UiMessages>().invoke_credits_incomplete());
        return;
    }

    Request request = std::move(pending_.front());
    pending_.pop_front();
    const auto on_error = [this, generation = generation_, request](const tidal::Error &) {
        if (generation == generation_)
            fail(request);
    };

    tidal::Params params{{"include", request.track_index ? "credits.artist" : "items.credits.artist"}};
    if (!request.cursor.empty())
        params.emplace_back("page[cursor]", request.cursor);

    if (request.track_index) {
        auto route = tidal::routes::track_credits(request.id);
        client_.get_json<tidal::TrackCredits>(
            std::move(route), std::move(params), tidal::parse_track_credits,
            [this, generation = generation_, request](tidal::TrackCredits page) mutable {
                if (generation != generation_)
                    return;
                if (!page.next_cursor.empty() && page.next_cursor == request.cursor) {
                    fail(std::move(request));
                    return;
                }

                const auto index = *request.track_index;
                auto &credits = tracks_[index].credits;
                std::move(page.credits.begin(), page.credits.end(), std::back_inserter(credits));
                publish(index, false);
                if (!page.next_cursor.empty()) {
                    request.cursor = std::move(page.next_cursor);
                    pending_.push_front(std::move(request));
                }
                load_next();
            },
            on_error);
        return;
    }

    auto route = tidal::routes::album_items(request.id);
    client_.get_json<tidal::CreditsPage>(
        std::move(route), std::move(params), tidal::parse_album_credits,
        [this, generation = generation_, request](tidal::CreditsPage page) mutable {
            if (generation != generation_)
                return;
            if (!page.next_cursor.empty() && page.next_cursor == request.cursor) {
                fail(std::move(request));
                return;
            }

            for (auto &track : page.tracks) {
                const auto index = tracks_.size();
                if (!track.next_cursor.empty())
                    pending_.push_back({track.id, std::move(track.next_cursor), index});
                tracks_.push_back(std::move(track));
                publish(index, false);
            }

            if (!page.next_cursor.empty()) {
                request.cursor = std::move(page.next_cursor);
                pending_.push_front(std::move(request));
            }
            load_next();
        },
        on_error);
}

void CreditsController::fail(Request request)
{
    if (request.track_index)
        publish(*request.track_index, true);
    failed_.push_back(std::move(request));
    load_next();
}

std::shared_ptr<slint::Model<CreditRole>> credit_roles(const tidal::TrackCredits &track)
{
    std::map<std::string_view, std::vector<CreditPerson>> names_by_role;
    for (const auto &credit : track.credits) {
        auto &people = names_by_role[credit.role.empty() ? std::string_view{"Other"} : credit.role];
        people.push_back({.artist_id = slint::SharedString{credit.artist_id}, .name = slint::SharedString{credit.name}});
    }

    std::vector<CreditRole> roles;
    roles.reserve(names_by_role.size());
    for (auto &[role, people] : names_by_role)
        roles.push_back({.title = slint::SharedString{role},
                         .people = std::make_shared<slint::VectorModel<CreditPerson>>(std::move(people))});

    return std::make_shared<slint::VectorModel<CreditRole>>(std::move(roles));
}

void CreditsController::publish(std::size_t index, bool incomplete)
{
    const auto &track = tracks_[index];
    CreditSection section{
        slint::SharedString{track.title}, track.disc, track.number,
        credit_roles(track), incomplete,
    };
    if (index == sections_->row_count())
        sections_->push_back(section);
    else
        sections_->set_row_data(index, section);
}

}
