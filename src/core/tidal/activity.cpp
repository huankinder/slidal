#include "activity.h"
#include "models.h"

namespace slidal::tidal
{
namespace
{
std::optional<ActivityPageData> parse_page(simdjson::dom::element root, bool inbox)
{
    auto data = json::array(root, "data");
    if (!data)
        return std::nullopt;
    const auto included = build_included_map(root);
    ActivityPageData page;
    page.cursor = next_page_cursor(root);
    if (auto meta = json::field(root, "meta"))
        page.seen_through_token = json::str(*meta, "seenThroughToken");
    for (auto item : *data) {
        auto attrs = json::field(item, "attributes");
        auto subject = relationship_first(item, "subject", included);
        if (!attrs || !subject)
            continue;
        auto details = json::field(*attrs, "activityDetails");
        auto media = json::field(*subject, "attributes");
        if (!details || !media)
            continue;
        const auto activity_type = json::str(*details, "activityType");
        const bool mix = activity_type == "HISTORY_MIX_READY";
        if (!mix && activity_type != "ALBUM_RELEASED")
            continue;
        FeedActivity entry;
        entry.id = json::str(item, "id");
        entry.target = json::str(*subject, "id");
        entry.timestamp = iso_timestamp_seconds(json::str(*attrs, "lastAt"));
        entry.unread = json::boolean(*attrs, "unread");
        entry.mix = mix;
        entry.inbox = inbox;
        entry.artwork = cover_url(artwork_files(*subject, "coverArt", included), 96);
        entry.title = mix ? json::str(*media, "name", json::str(*details, "period"))
                          : json::str(*media, "title");
        entry.description = json::str(*media, "description");
        if (!mix) {
            entry.album_type = json::str(*media, "albumType");
            entry.artists = parse_artists(*subject, included);
            entry.is_explicit = json::boolean(*media, "explicit");
        }
        if (!entry.id.empty() && !entry.target.empty() && !entry.title.empty())
            page.items.push_back(std::move(entry));
    }
    return page;
}
}

void fetch_activity_page(TidalClient &client, bool inbox, std::string cursor,
                         std::function<void(ActivityPageData)> ready,
                         std::function<void(const Error &)> failed)
{
    Params params{{"filter[owners.id]", "me"}, {"filter[surface]", inbox ? "INBOX" : "FEED"},
                  {"include", "subject,subject.coverArt,subject.artists"}};
    if (!cursor.empty())
        params.emplace_back("page[cursor]", std::move(cursor));
    client.get_json<ActivityPageData>({routes::openapi_base, "userFeedItems", routes::jsonapi_accept},
        std::move(params), [inbox](auto root) { return parse_page(root, inbox); },
        std::move(ready), std::move(failed));
}

void mark_activity_seen(TidalClient &client, std::string_view feed_token, std::string_view inbox_token,
                        std::function<void()> done, std::function<void(const Error &)> failed)
{
    const auto body = json::emit([&](json::Writer &writer) {
        writer.obj("data", [&](json::Writer &data) {
            data.kv("id", "me");
            data.kv("type", "userFeeds");
            data.obj("attributes", [&](json::Writer &attributes) {
                attributes.obj("feed", [&](json::Writer &feed) {
                    feed.kv("seenThroughToken", feed_token);
                });
                attributes.obj("inbox", [&](json::Writer &inbox) {
                    inbox.kv("seenThroughToken", inbox_token);
                });
            });
        });
    });
    client.mutate_json<bool>(http_method::patch, {routes::openapi_base, "userFeeds/me", routes::jsonapi_accept},
        {}, body, [](auto root) -> std::optional<bool> {
            if (json::field(root, "data"))
                return true;
            return std::nullopt;
        },
        [done = std::move(done)](bool) { done(); }, std::move(failed));
}
}
