#include "artwork.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <stdexcept>
#include <utility>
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

constexpr float swatch_lightness_tolerance = 0.18f;
constexpr float full_range_lightness = 0.30f;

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
    float coverage = 0;
};

// Pool adjacent hues so a photograph or gradient can compete with a single flat color.
class HueCoverage
{
  public:
    void add(const Sample &sample)
    {
        const auto [index, fraction] = position(sample.hue);
        const float mass = sample.population * color_strength(sample);
        bins_[index] += mass * (1 - fraction);
        bins_[(index + 1) % bin_count] += mass * fraction;
    }

    float share(float hue, unsigned visible_count) const
    {
        const auto [index, fraction] = position(hue);
        return std::lerp(nearby(index), nearby((index + 1) % bin_count), fraction) / visible_count;
    }

    static float color_strength(const Sample &sample)
    {
        // HSL saturation alone can mistake a near-white or near-black cast for vivid ink.
        const float range = 510.f * sample.saturation * std::min(sample.lightness, 1.f - sample.lightness);
        return std::clamp((range - 12.f) / 32.f, 0.f, 1.f);
    }

  private:
    static constexpr int bin_count = 24;
    std::array<float, bin_count> bins_{};

    static std::pair<int, float> position(float hue)
    {
        const float coordinate = hue * bin_count;
        const int index = static_cast<int>(coordinate);
        return {index % bin_count, coordinate - index};
    }

    float nearby(int index) const
    {
        const auto bin = [&](int offset) { return bins_[(index + offset + bin_count) % bin_count]; };
        return bin(0) + bin(-1) + bin(1) + 0.5f * (bin(-2) + bin(2));
    }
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

slint::Color shade(const Sample &source, float lightness, float saturation_limit, float strength)
{
    // Keep a near-black sample's faint RGB cast from growing as its lightness changes.
    const float source_half_chroma = source.saturation * std::min(source.lightness, 1.f - source.lightness);
    const float saturation = std::min(source.saturation, saturation_limit);
    const float half_chroma = strength * std::min(source_half_chroma, saturation * std::min(lightness, 1.f - lightness));
    auto channel = [&](float offset) {
        float angle = std::fmod(offset + source.hue * 12, 12.f);
        float shape = std::clamp(std::min(angle - 3, 9 - angle), -1.f, 1.f);
        return static_cast<uint8_t>(std::lround(255 * (lightness - half_chroma * shape)));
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

ArtworkPalette artwork_palette(const slint::Image &cover, float area_weight)
{
    std::vector<SampledPixel> collected;
    unsigned visible_count = 0;
    unsigned lightness_sum = 0;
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
                    if (p.a < 125)
                        continue;
                    const auto low = std::min({p.r, p.g, p.b});
                    ++visible_count;
                    lightness_sum += low + std::max({p.r, p.g, p.b});
                    // A white field counts toward the cover's brightness even though it supplies no swatch.
                    if (low > 250)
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

    area_weight = std::clamp(area_weight, 0.f, 1.f);
    if (area_weight > 0 && visible_count > 0) {
        HueCoverage hues;
        for (const auto &candidate : samples)
            hues.add(candidate);
        for (auto &candidate : samples)
            candidate.coverage = hues.share(candidate.hue, visible_count);
    }
    const auto strength = [area_weight](const Sample &source) {
        // A hue covering a quarter of the visible image already deserves its full intensity.
        const float support = std::min(1.f, source.coverage / 0.25f);
        return std::lerp(1.f, support, area_weight * HueCoverage::color_strength(source));
    };
    const float mean_lightness = visible_count ? lightness_sum / (510.f * visible_count) : 0.f;
    const float lightness_scale = std::min(1.f, mean_lightness / full_range_lightness);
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
                                + float(candidate.population) / largest
                                + 3 * area_weight * candidate.coverage * HueCoverage::color_strength(candidate);
            if (score > best) {
                best = score;
                closest = &candidate;
            }
            if (light_delta <= swatch_lightness_tolerance && (target.vibrant ? candidate.saturation >= 0.35f : candidate.saturation <= 0.4f)
                && score > best_match) {
                best_match = score;
                match = &candidate;
            }
        }
        if (match) {
            const float ceiling = (target.lightness + swatch_lightness_tolerance) * lightness_scale;
            const float intensity = strength(*match);
            palette[i] = match->lightness <= ceiling && intensity == 1.f
                ? match->color
                : shade(*match, std::min(ceiling, match->lightness), match->saturation, intensity);
        } else if (closest) {
            palette[i] = shade(*closest, target.lightness * lightness_scale, saturation, strength(*closest));
        } else {
            const auto gray = static_cast<uint8_t>(std::lround(255 * (target.lightness * 0.55f)));
            palette[i] = slint::Color::from_rgb_uint8(gray, gray, gray);
        }
    }
    return palette;
}

std::string resolve_artwork_colors(std::string_view expression, const ArtworkPalette &player,
                                   const ArtworkPalette &album, ArtworkSources *sources)
{
    std::string result;
    for (;;) {
        const auto start = expression.find("artwork(");
        if (start == expression.npos) {
            result += expression;
            return result;
        }
        auto prefix = expression.substr(0, start);
        const bool from_album = prefix.ends_with("album-");
        if (from_album)
            prefix.remove_suffix(6);
        if (sources) {
            sources->album |= from_album;
            sources->player |= !from_album;
        }
        const auto &palette = from_album ? album : player;
        result += prefix;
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
