#include "card_rows.h"

#include "controllers/cover_loader.h"

#include <cstddef>
#include <string>
#include <utility>

namespace slidal
{

MediaKind to_media_kind(tidal::MediaCardKind kind)
{
    switch (kind) {
    case tidal::MediaCardKind::album:
        return MediaKind::Album;
    case tidal::MediaCardKind::artist:
        return MediaKind::Artist;
    case tidal::MediaCardKind::playlist:
        return MediaKind::Playlist;
    case tidal::MediaCardKind::mix:
        return MediaKind::Mix;
    case tidal::MediaCardKind::track:
        return MediaKind::Track;
    case tidal::MediaCardKind::folder:
        return MediaKind::Folder;
    case tidal::MediaCardKind::video:
        return MediaKind::Video;
    }
    return MediaKind::None;
}

MediaCardRef to_card_ref(const tidal::MediaCard &card, slint::Image cover)
{
    return {
        slint::SharedString{card.id},
        slint::SharedString{card.title},
        slint::SharedString{card.subtitle},
        std::move(cover),
        to_media_kind(card.kind),
        slint::SharedString{card.owner_id},
        card.artist_id,
        card.item_count,
        card.duration,
        card.is_explicit,
        slint::SharedString{card.release_date.substr(0, 4)},
    };
}

void append_card_rows(CoverLoader &covers,
                      const std::shared_ptr<slint::VectorModel<MediaCardRef>> &model,
                      std::span<const tidal::MediaCard> cards, std::function<bool()> is_current)
{
    for (const auto &card : cards) {
        const auto index = model->row_count();
        model->push_back(to_card_ref(card));
        const std::string url = tidal::cover_url(card.cover, k_card_cover_size);
        if (url.empty())
            continue;

        if (auto cached = covers.get(url); cached.size().width > 0) {
            auto row = model->row_data(index).value();
            row.cover = std::move(cached);
            model->set_row_data(index, row);
            continue;
        }

        covers.when_ready(url, [model, index, is_current](slint::Image image) {
            if (is_current && !is_current())
                return;
            auto row = model->row_data(index).value();
            row.cover = std::move(image);
            model->set_row_data(index, row);
        });
    }
}

std::shared_ptr<slint::VectorModel<MediaCardRef>>
build_card_model(CoverLoader &covers, std::span<const tidal::MediaCard> cards,
                 std::function<bool()> is_current)
{
    auto model = std::make_shared<slint::VectorModel<MediaCardRef>>();
    append_card_rows(covers, model, cards, std::move(is_current));
    return model;
}

}
