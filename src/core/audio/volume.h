#pragma once

#include <algorithm>
#include <cmath>

namespace slidal::audio
{

enum class VolumeCurve { perceptual, linear };

struct Volume {
    // Keep fractional positions when changing curves. Only the slider rounds to whole steps.
    double percent{70.0};
    VolumeCurve curve{VolumeCurve::perceptual};

    bool operator==(const Volume &) const = default;

    [[nodiscard]] double gain() const
    {
        if (percent <= 0.0)
            return 0.0;
        if (curve == VolumeCurve::linear)
            return percent / 100.0;
        return std::pow(10.0, (percent - 100.0) * 0.03);
    }

    [[nodiscard]] int slider_percent() const
    {
        if (percent <= 0.0)
            return 0;
        if (percent >= 100.0)
            return 100;
        return std::clamp(static_cast<int>(std::lround(percent)), 1, 99);
    }

    void set_curve(VolumeCurve next)
    {
        if (curve == next)
            return;
        if (percent > 0.0 && percent < 100.0) {
            const double level = gain();
            percent = next == VolumeCurve::linear ? level * 100.0
                                                  : std::clamp(100.0 + std::log10(level) / 0.03, 0.0, 100.0);
        }
        curve = next;
    }
};

} // namespace slidal::audio
