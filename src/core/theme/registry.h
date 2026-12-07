#pragma once

#include <span>
#include <string>
#include <string_view>

namespace slidal::theme
{
inline constexpr std::string_view root_selector = ":root";

enum State { selected = 1,
             hovered = 2 };

enum class Property {
    Variable,
#define THEME_PROPERTY(id, name, syntax, field) id,
#include "properties.def"
#undef THEME_PROPERTY
#define THEME_VALUE(method, id, syntax) id,
#include "value-types.def"
#undef THEME_VALUE
};

struct PropertySpec {
    std::string_view name, syntax, binding;
    Property kind;
    bool contextual;
    unsigned states;
};

struct TargetSpec {
    std::string_view selector, status, source, access, pending, base;
    unsigned states, preview;
    std::span<const PropertySpec> properties;
    const PropertySpec *property(std::string_view name) const;
};

std::span<const TargetSpec> registry();
const TargetSpec *find_target(std::string_view canonical);

struct Selector {
    const TargetSpec &target;
    unsigned states;
};

// Throws invalid_argument with a diagnostic suitable for the stylesheet's source location.
Selector parse_selector(std::string_view text);
} // namespace slidal::theme
