#pragma once

#include <slint.h>

namespace slidal
{

using CoverPixels = slint::SharedPixelBuffer<slint::Rgba8Pixel>;

struct CoverPose {
    float pitch{};
    float yaw{};
    float light_x{0.5f};
    float light_y{0.5f};
    float light{};

    [[nodiscard]] static CoverPose target(float x, float y, float tilt_degrees, float shine);
    [[nodiscard]] bool flat() const { return pitch == 0 && yaw == 0 && light == 0; }
};

class CoverSpring {
  public:
    bool advance(const CoverPose &target, float seconds);
    CoverPose pose;

  private:
    CoverPose velocity{0, 0, 0, 0, 0};
};

[[nodiscard]] CoverPixels project_cover(const CoverPixels &source, const CoverPose &pose, float side, float perspective);

} // namespace slidal
