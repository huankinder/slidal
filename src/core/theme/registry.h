#pragma once

#include <span>
#include <string>
#include <string_view>

namespace slidal::theme
{
inline constexpr std::string_view root_selector = ":root";

struct StateSpec {
    std::string_view name;
    unsigned bit;
};

std::span<const StateSpec> state_registry();
unsigned state_bit(std::string_view name);
std::string state_names(unsigned bits);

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
    std::string_view name;
    std::string_view syntax;
    std::string_view binding;
    Property kind;
    bool contextual;
    unsigned states;
};

enum class ChildState {
    Owner,
    Independent,
    Base
};

struct ChildSpec {
    std::string_view selector;
    ChildState state;
};

struct TargetSpec {
    std::string_view selector;
    std::string_view status;
    std::string_view source;
    std::string_view access;
    std::string_view pending;
    std::string_view base;
    unsigned states;
    unsigned preview;
    std::span<const PropertySpec> properties;
    std::span<const ChildSpec> children;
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
