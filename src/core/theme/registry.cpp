#include "registry.h"
#include "theme_registry.generated.h"

#include <algorithm>
#include <stdexcept>

namespace slidal::theme
{
std::span<const TargetSpec> registry()
{
    return generated::entries;
}

std::span<const StateSpec> state_registry()
{
    return generated::states;
}

unsigned state_bit(std::string_view name)
{
    for (const auto &state : state_registry())
        if (state.name == name)
            return state.bit;
    return 0;
}

std::string state_names(unsigned bits)
{
    std::string names;
    for (const auto &state : state_registry())
        if (bits & state.bit)
            names += ":" + std::string(state.name);
    return names;
}

const TargetSpec *find_target(std::string_view canonical)
{
    const auto entries = registry();
    const auto it =
        std::lower_bound(entries.begin(), entries.end(), canonical, [](const TargetSpec &entry, std::string_view name) {
            return entry.selector < name;
        });
    return it != entries.end() && it->selector == canonical ? &*it : nullptr;
}

const PropertySpec *TargetSpec::property(std::string_view name) const
{
    for (const auto &spec : properties)
        if (spec.kind == Property::Variable
                ? (name.starts_with("--") && name.size() > 2 &&
                   name.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-", 2) ==
                       name.npos)
                : spec.name == name)
            return &spec;
    return nullptr;
}

Selector parse_selector(std::string_view text)
{
    auto invalid = [&](std::string prefix) {
        return std::invalid_argument(prefix + std::string(text));
    };
    auto space = [&] {
        text.remove_prefix(std::min(text.find_first_not_of(" \t\r\n"), text.size()));
    };
    std::string canonical;
    unsigned states = 0;
    if (text == root_selector) {
        canonical = text;
    } else {
        while (true) {
            space();
            if (!text.starts_with('.'))
                throw invalid("expected a role in ");
            auto end = text.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-", 1);
            auto name = text.substr(0, end);
            if (name.size() == 1)
                throw invalid("empty role in ");
            const bool owner = canonical.empty();
            if (!owner)
                canonical += " > ";
            canonical += name;
            text.remove_prefix(name.size());
            while (text.starts_with(':')) {
                if (!owner)
                    throw invalid("expected states on the owning role before ");
                text.remove_prefix(1);
                auto state = text.substr(0, text.find_first_not_of("abcdefghijklmnopqrstuvwxyz-"));
                const auto flag = state_bit(state);
                if (!flag)
                    throw invalid("unknown state ");
                if (states & flag)
                    throw invalid("duplicate state ");
                states |= flag;
                text.remove_prefix(state.size());
            }
            space();
            if (text.empty())
                break;
            if (!text.starts_with('>'))
                throw invalid("expected '>' before ");
            text.remove_prefix(1);
        }
    }
    auto target = find_target(canonical);
    if (!target)
        throw std::invalid_argument("unknown selector " + canonical);
    if (target->properties.empty())
        throw std::invalid_argument(canonical + " (" + std::string(target->status) + ") has no stylesheet bindings");
    if (states & ~target->states)
        throw std::invalid_argument("unsupported state on " + canonical);
    return {*target, states};
}
} // namespace slidal::theme
