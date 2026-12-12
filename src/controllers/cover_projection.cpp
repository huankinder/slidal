#include "cover_projection.h"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace slidal
{

CoverPose CoverPose::target(float x, float y, float tilt_degrees, float shine)
{
    if (x < 0 || y < 0 || x > 1 || y > 1)
        return {};
    const float edge = std::min({x, y, 1 - x, 1 - y});
    const float weight = std::clamp(edge / 0.15f, 0.f, 1.f);
    const float tilt = std::clamp(tilt_degrees, 0.f, 18.f) * std::numbers::pi_v<float> / 180.f * weight;
    return {(1 - 2 * y) * tilt, (2 * x - 1) * tilt, 1 - x, 1 - y, shine * weight};
}

bool CoverSpring::advance(const CoverPose &target, float seconds)
{
    bool moving = false;
    const auto step = [&](float &position, float &speed, float goal) {
        // Exact solution of the damped spring with stiffness 200 and damping 30.
        const float delta = position - goal;
        const float a = (2 * delta + speed / 10) * std::exp(-10 * seconds);
        const float b = (-delta - speed / 10) * std::exp(-20 * seconds);
        speed = -10 * a - 20 * b;
        position = goal + a + b;
        if (std::abs(a + b) < 0.0002f && std::abs(speed) < 0.003f) {
            position = goal;
            speed = 0;
        } else {
            moving = true;
        }
    };
    step(pose.pitch, velocity.pitch, target.pitch);
    step(pose.yaw, velocity.yaw, target.yaw);
    step(pose.light_x, velocity.light_x, target.light_x);
    step(pose.light_y, velocity.light_y, target.light_y);
    step(pose.light, velocity.light, target.light);
    return moving;
}

CoverPixels project_cover(const CoverPixels &source, const CoverPose &pose, float side, float perspective)
{
    if (source.width() == 0 || source.height() == 0 || side <= 0)
        return {};
    const int size = std::clamp(static_cast<int>(std::ceil(side)), 128, 1024);
    // Allow room for the corners to project beyond the unrotated square.
    const int extent = size + size / 4;
    CoverPixels result(extent, extent);
    auto *out = result.begin();
    const float cx = std::cos(pose.pitch), sx = std::sin(pose.pitch);
    const float cy = std::cos(pose.yaw), sy = std::sin(pose.yaw);
    const float distance = std::max(1.15f, perspective / side);
    const float plane = distance * cx * cy;
    const int width = static_cast<int>(source.width());
    const int height = static_cast<int>(source.height());
    const auto *pixels = source.cbegin();
    const float span = std::hypot(std::max(pose.light_x, 1 - pose.light_x),
                                  std::max(pose.light_y, 1 - pose.light_y));
    const float falloff = 1.f / (0.64f * span * span);
    for (int j = 0; j < extent; ++j) {
        const float y = (j + 0.5f - extent / 2.f) / size;
        for (int i = 0; i < extent; ++i, ++out) {
            const float x = (i + 0.5f - extent / 2.f) / size;
            // Intersect a camera ray with the rotated plane, then map back to texture coordinates.
            const float t = plane / (plane - x * sy + y * sx * cy);
            const float z = distance * (1 - t);
            const float u = 0.5f + t * (x * cy + y * sx * sy) - z * cx * sy;
            const float v = 0.5f + t * y * cx + z * sx;
            const float edge = std::min({u, v, 1 - u, 1 - v});
            if (edge < 0) {
                *out = {};
                continue;
            }
            const float tx = u * (width - 1), ty = v * (height - 1);
            const int ix = static_cast<int>(tx), iy = static_cast<int>(ty);
            const auto *top = pixels + iy * width + ix;
            const auto *bottom = iy + 1 < height ? top + width : top;
            const int next = ix + 1 < width ? 1 : 0;
            const float dx = u - pose.light_x, dy = v - pose.light_y;
            const float radius = std::max(0.f, 1 - std::sqrt(dx * dx + dy * dy) * std::sqrt(falloff));
            const float light = pose.light * radius * radius * (1 + 0.25f * (1 - radius));
            auto channel = [&](auto member) {
                const float a = top->*member + (top[next].*member - top->*member) * (tx - ix);
                const float b = bottom->*member + (bottom[next].*member - bottom->*member) * (tx - ix);
                const float value = a + (b - a) * (ty - iy);
                return static_cast<unsigned char>(std::clamp(value + light * (255 - value) + 0.5f, 0.f, 255.f));
            };
            using Pixel = slint::Rgba8Pixel;
            *out = {channel(&Pixel::r), channel(&Pixel::g), channel(&Pixel::b),
                    static_cast<unsigned char>(255 * std::min(1.f, edge * size))};
        }
    }
    return result;
}

} // namespace slidal
