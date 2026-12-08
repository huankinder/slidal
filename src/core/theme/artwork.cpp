#include "artwork.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <stdexcept>
#include <vector>

namespace slidal::theme
{
namespace
{
struct Swatch {
    std::string_view name;
    float lightness;
    bool vibrant;
};

constexpr std::array<Swatch, 6> swatches{{
    {"vibrant", 0.50f, true},
    {"dark-vibrant", 0.26f, true},
    {"light-vibrant", 0.74f, true},
    {"muted", 0.50f, false},
    {"dark-muted", 0.26f, false},
    {"light-muted", 0.74f, false},
}};

struct Bucket {
    int count = 0;
    int red = 0;
    int green = 0;
    int blue = 0;
};

struct SampledPixel {
    uint16_t key;
    slint::Rgb8Pixel rgb;
};

struct Sample {
    float hue;
    float saturation;
    float lightness;
    slint::Color color;
    int population;
};

Sample sample(const Bucket &bucket)
{
    const int red = bucket.red / bucket.count;
    const int green = bucket.green / bucket.count;
    const int blue = bucket.blue / bucket.count;
    const int high = std::max({red, green, blue});
    const int low = std::min({red, green, blue});
    const float range = float(high - low);
    const float lightness = (high + low) / 510.f;
    float hue = 0;
    float saturation = 0;
    if (range > 0) {
        saturation = range / (255.f - std::abs(high + low - 255));
        if (high == red)
            hue = (green - blue) / range;
        else if (high == green)
            hue = (blue - red) / range + 2;
        else
            hue = (red - green) / range + 4;
        hue = std::fmod(hue / 6 + 1, 1.f);
    }
    return {hue, saturation, lightness, slint::Color::from_rgb_uint8(red, green, blue), bucket.count};
}

slint::Color from_hsl(float hue, float saturation, float lightness)
{
    auto channel = [&](float offset) {
        float angle = std::fmod(offset + hue * 12, 12.f);
        float shape = std::clamp(std::min(angle - 3, 9 - angle), -1.f, 1.f);
        return static_cast<uint8_t>(std::lround(255 * (lightness - saturation * std::min(lightness, 1 - lightness) * shape)));
    };
    return slint::Color::from_rgb_uint8(channel(0), channel(8), channel(4));
}

std::string_view trim(std::string_view value)
{
    auto first = value.find_first_not_of(" \t\r\n");
    if (first == value.npos)
        return {};
    return value.substr(first, value.find_last_not_of(" \t\r\n") - first + 1);
}
}

ArtworkPalette artwork_palette(const slint::Image &cover)
{
    std::vector<SampledPixel> collected;
    if (cover.size().width > 0) {
        if (auto pixels = cover.to_rgba8()) {
            const unsigned step_x = std::max(1u, (pixels->width() + 95) / 96);
            const unsigned step_y = std::max(1u, (pixels->height() + 95) / 96);
            const size_t columns = (pixels->width() + step_x - 1) / step_x;
            const size_t rows = (pixels->height() + step_y - 1) / step_y;
            collected.reserve(columns * rows);
            const auto *data = pixels->cbegin();
            for (unsigned y = step_y / 2; y < pixels->height(); y += step_y) {
                const auto *row = data + size_t(y) * pixels->width();
                for (unsigned x = step_x / 2; x < pixels->width(); x += step_x) {
                    const auto &p = row[x];
                    if (p.a < 125 || std::min({p.r, p.g, p.b}) > 250)
                        continue;
                    const uint16_t key = ((p.r >> 3) << 10) | ((p.g >> 3) << 5) | (p.b >> 3);
                    collected.push_back({key, {p.r, p.g, p.b}});
                }
            }
        }
    }

    std::vector<Sample> samples;
    int largest = 1;
    // Swatches with equal scores retain the first bucket in RGB key order.
    if (!std::ranges::is_sorted(collected, {}, &SampledPixel::key))
        std::ranges::sort(collected, {}, &SampledPixel::key);
    for (auto it = collected.begin(); it != collected.end();) {
        const auto key = it->key;
        Bucket bucket;
        do {
            ++bucket.count;
            bucket.red += it->rgb.r;
            bucket.green += it->rgb.g;
            bucket.blue += it->rgb.b;
            ++it;
        } while (it != collected.end() && it->key == key);
        samples.push_back(sample(bucket));
        largest = std::max(largest, bucket.count);
    }

    ArtworkPalette palette;
    for (size_t i = 0; i < swatches.size(); ++i) {
        const auto &target = swatches[i];
        const float saturation = target.vibrant ? 1.f : 0.3f;
        const Sample *closest = nullptr;
        const Sample *match = nullptr;
        float best = -1;
        float best_match = -1;
        for (const auto &candidate : samples) {
            const float light_delta = std::abs(candidate.lightness - target.lightness);
            const float score = 6 * (1 - light_delta) + 3 * (1 - std::abs(candidate.saturation - saturation))
                + float(candidate.population) / largest;
            if (score > best) {
                best = score;
                closest = &candidate;
            }
            if (light_delta <= 0.18f && (target.vibrant ? candidate.saturation >= 0.35f : candidate.saturation <= 0.4f)
                && score > best_match) {
                best_match = score;
                match = &candidate;
            }
        }
        if (match)
            palette[i] = match->color;
        else if (closest) {
            // Raising almost-black artwork to mid gray must not amplify a tiny RGB cast.
            const float source_chroma = closest->saturation * (1.f - std::abs(2.f * closest->lightness - 1.f));
            const float target_range = 1.f - std::abs(2.f * target.lightness - 1.f);
            palette[i] = from_hsl(closest->hue, std::min({closest->saturation, saturation, source_chroma / target_range}),
                                  target.lightness);
        } else
            palette[i] = from_hsl(0, 0, target.lightness * 0.55f);
    }
    return palette;
}

std::string resolve_artwork_colors(std::string_view expression, const ArtworkPalette &palette)
{
    std::string result;
    for (;;) {
        const auto start = expression.find("artwork(");
        result += expression.substr(0, start);
        if (start == expression.npos)
            return result;
        expression.remove_prefix(start + 8);
        const auto end = expression.find(')');
        if (end == expression.npos)
            throw std::runtime_error("Unclosed artwork color");
        const auto args = expression.substr(0, end);
        const auto comma = args.find(',');
        const auto name = trim(args.substr(0, comma));
        auto swatch = std::find_if(swatches.begin(), swatches.end(), [&](const Swatch &item) {
            return item.name == name;
        });
        if (swatch == swatches.end())
            throw std::runtime_error("Unknown artwork swatch " + std::string(name));
        float opacity = 1;
        if (comma != args.npos) {
            auto alpha = trim(args.substr(comma + 1));
            if (alpha.empty())
                throw std::runtime_error("Expected artwork opacity from 0 to 1");
            auto [last, error] = std::from_chars(alpha.data(), alpha.data() + alpha.size(), opacity);
            if (error != std::errc{} || last != alpha.data() + alpha.size() || !std::isfinite(opacity) || opacity < 0 || opacity > 1)
                throw std::runtime_error("Expected artwork opacity from 0 to 1");
        }
        const auto ink = palette[swatch - swatches.begin()];
        char hex[10];
        std::snprintf(hex, sizeof(hex), "#%02x%02x%02x%02x", unsigned(ink.red()), unsigned(ink.green()),
                      unsigned(ink.blue()), unsigned(std::lround(opacity * 255)));
        result += hex;
        expression.remove_prefix(end + 1);
    }
}
}
