#pragma once

#include <slint.h>
#include <array>
#include <string>
#include <string_view>

namespace slidal::theme
{
using ArtworkPalette = std::array<slint::Color, 6>;
struct ArtworkSources {
    bool player = false;
    bool album = false;
};

ArtworkPalette artwork_palette(const slint::Image &cover, float area_weight = 0.f);
std::string resolve_artwork_colors(std::string_view expression, const ArtworkPalette &player,
                                   const ArtworkPalette &album, ArtworkSources *sources = nullptr);
}
