#include "stylesheet.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <limits>
#include <regex>
#include <set>
#include <stdexcept>
#include <tuple>

namespace slidal::theme
{
std::string path_utf8(const std::filesystem::path &path)
{
    const auto name = path.generic_u8string();
    return {name.begin(), name.end()};
}

namespace
{
std::string trim(std::string_view s)
{
    const auto first = s.find_first_not_of(" \t\r\n");
    if (first == s.npos)
        return {};
    return std::string(s.substr(first, s.find_last_not_of(" \t\r\n") - first + 1));
}

class Parser
{
  public:
    Parser(std::string text, const std::filesystem::path &file, unsigned layer, std::vector<Declaration> &rules)
        : text_(std::move(text)), file_(file), layer_(layer), rules_(rules)
    {
    }

    void parse()
    {
        // Mask comments in place to preserve declaration coordinates.
        char quote = 0;
        for (size_t i = 0; i < text_.size(); ++i) {
            if (quote) {
                if (text_[i] == quote)
                    quote = 0;
            } else if (text_[i] == '"' || text_[i] == '\'') {
                quote = text_[i];
            } else if (text_.compare(i, 2, "/*") == 0) {
                auto end = text_.find("*/", i + 2);
                if (end == text_.npos)
                    fail(i, "unterminated comment");
                for (; i < end + 2; ++i)
                    if (text_[i] != '\n')
                        text_[i] = ' ';
                --i;
            }
        }
        block(std::numeric_limits<float>::infinity(), false);
    }

  private:
    std::pair<size_t, size_t> position(size_t offset) const
    {
        auto prefix = std::string_view(text_).substr(0, offset);
        auto line = std::count(prefix.begin(), prefix.end(), '\n') + 1;
        return {size_t(line), offset - prefix.rfind('\n')};
    }

    [[noreturn]] void fail(size_t offset, std::string_view message) const
    {
        if (file_.empty())
            throw std::runtime_error(std::string(message));
        auto [line, col] = position(offset);
        throw std::runtime_error(path_utf8(file_) + ":" + std::to_string(line) + ":" + std::to_string(col) + " " +
                                 std::string(message));
    }

    void space()
    {
        cursor_ = std::min(text_.find_first_not_of(" \r\n\t", cursor_), text_.size());
    }

    std::string read_until(char delimiter)
    {
        auto start = cursor_;
        auto end = text_.find_first_of(std::string("{};") + delimiter, start);
        if (end == text_.npos || text_[end] != delimiter)
            fail(start, std::string("expected '") + delimiter + "'");
        cursor_ = end + 1;
        return trim(std::string_view(text_).substr(start, end - start));
    }

    void block(float max_width, bool nested)
    {
        static const std::regex media(R"(@media\s*\(\s*max-width\s*:\s*([0-9]+(?:\.[0-9]+)?)px\s*\))");
        for (;;) {
            space();
            if (cursor_ == text_.size()) {
                if (nested)
                    fail(cursor_, "unclosed media block");
                return;
            }
            if (nested && text_[cursor_] == '}') {
                ++cursor_;
                return;
            }
            auto start = cursor_;
            auto selector = read_until('{');
            std::smatch m;
            if (std::regex_match(selector, m, media)) {
                if (nested)
                    fail(start, "nested media queries are unsupported");
                block(std::stof(m[1].str()), true);
                continue;
            }
            const auto matched = [&] {
                try {
                    return parse_selector(selector);
                } catch (const std::invalid_argument &error) {
                    fail(start, error.what());
                }
            }();
            for (;;) {
                space();
                if (cursor_ == text_.size())
                    fail(cursor_, "unclosed rule");
                if (text_[cursor_] == '}') {
                    ++cursor_;
                    break;
                }
                auto offset = cursor_;
                auto property = read_until(':');
                const auto *spec = matched.target.property(property);
                if (!spec)
                    fail(offset, "unsupported property " + property + " on " + selector);
                if (matched.states & ~spec->states)
                    fail(offset, "unsupported state for " + property + " on " + selector);
                auto end = text_.find_first_of(";{}", cursor_);
                if (end == text_.npos || text_[end] == '{')
                    fail(cursor_, "invalid declaration");
                auto value = trim(std::string_view(text_).substr(cursor_, end - cursor_));
                if (value.empty())
                    fail(cursor_, "expected a value");
                auto [line, col] = position(offset);
                rules_.push_back({matched.target.selector, matched.states, max_width, layer_, spec->kind, property,
                                  value, selector, file_, line, col});
                if (property == "padding") {
                    for (auto side : {"padding-left", "padding-right", "padding-top", "padding-bottom"}) {
                        const auto *edge = matched.target.property(side);
                        if (edge && !(matched.states & ~edge->states))
                            rules_.push_back({matched.target.selector, matched.states, max_width, layer_, edge->kind,
                                              side, value, selector, file_, line, col});
                    }
                }
                cursor_ = end + (text_[end] == ';');
            }
        }
    }

    std::string text_;
    const std::filesystem::path &file_;
    unsigned layer_;
    std::vector<Declaration> &rules_;
    size_t cursor_ = 0;
};

std::map<Target, int> ancestry(Target target)
{
    std::map<Target, int> order;
    int depth = 0;
    for (auto part = find_target(target); part; part = part->base.empty() ? nullptr : find_target(part->base))
        order.emplace(part->selector, depth--);
    return order;
}

bool applies(const Declaration &d, Target target, unsigned states, float width, const std::map<Target, int> &parts)
{
    if (!parts.contains(d.target) || (states & d.states) != d.states || width > d.max_width)
        return false;
    if (d.target == target || d.kind == Property::Variable)
        return true;
    const auto *prop = find_target(d.target)->property(d.property);
    const auto *local = find_target(target)->property(d.property);
    return prop->contextual && local && local->kind == prop->kind;
}

auto rank(const Declaration &d, const std::map<Target, int> &parts)
{
    return std::tuple{d.layer, parts.at(d.target), std::popcount(d.states)};
}

template <typename Lookup> Value substitute(const Declaration &declaration, Lookup lookup)
{
    Value value{declaration.value, &declaration, {}};
    while (value.text.starts_with("var(") && value.text.ends_with(')')) {
        auto args = std::string_view(value.text).substr(4, value.text.size() - 5);
        auto comma = args.find(',');
        auto name = trim(args.substr(0, comma));
        if (!name.starts_with("--") || name.size() == 2)
            throw std::runtime_error(declaration.diagnostic("Invalid variable name " + name));
        if (const Value *variable = lookup(name)) {
            value.variables.push_back(variable->source);
            value.variables.insert(value.variables.end(), variable->variables.begin(), variable->variables.end());
            value.text = variable->text;
            break;
        }
        if (comma == args.npos)
            throw std::runtime_error(declaration.diagnostic("undefined variable " + name));
        value.text = trim(args.substr(comma + 1));
    }
    return value;
}
} // namespace

std::string Declaration::location() const
{
    if (file.empty())
        return "Inspector preview";
    return path_utf8(file) + ":" + std::to_string(line) + ":" + std::to_string(column);
}

std::string Declaration::diagnostic(std::string_view message) const
{
    return file.empty() ? std::string(message) : location() + " " + std::string(message);
}

void Stylesheet::append(std::string text, const std::filesystem::path &file, unsigned layer)
{
    Parser(std::move(text), file, layer, rules_).parse();
}

std::vector<float> Stylesheet::breakpoints() const
{
    std::set<float> widths;
    for (const auto &r : rules_)
        if (std::isfinite(r.max_width))
            widths.insert(r.max_width);
    widths.insert(std::numeric_limits<float>::infinity());
    return {widths.begin(), widths.end()};
}

unsigned Stylesheet::relevant_states(Target target) const
{
    const auto parts = ancestry(target);
    unsigned mask = 0;
    for (const auto &d : rules_)
        if (parts.contains(d.target))
            mask |= d.states;
    return mask;
}

Properties Stylesheet::variables(Target target, unsigned states, float width, const Properties &inherited) const
{
    const auto parts = ancestry(target);
    std::map<std::string, const Declaration *> local;
    for (const auto &d : rules_) {
        if (d.kind != Property::Variable || !parts.contains(d.target) || (d.states & states) != d.states ||
            width > d.max_width)
            continue;
        auto &winner = local[d.property];
        if (!winner || rank(*winner, parts) <= rank(d, parts))
            winner = &d;
    }
    auto result = inherited;
    for (const auto &[name, _] : local)
        result.erase(name);
    std::set<std::string> resolving;
    std::function<const Value *(const std::string &)> lookup = [&](const std::string &name) -> const Value * {
        if (const auto it = result.find(name); it != result.end())
            return &it->second;
        const auto it = local.find(name);
        if (it == local.end())
            return nullptr;
        if (!resolving.insert(name).second)
            throw std::runtime_error(it->second->diagnostic("variable cycle at " + name));
        auto value = substitute(*it->second, lookup);
        resolving.erase(name);
        return &result.emplace(name, std::move(value)).first->second;
    };
    for (const auto &[name, _] : local)
        lookup(name);
    for (const auto &d : rules_)
        if (d.kind == Property::Variable && parts.contains(d.target) && (d.states & states) == d.states &&
            width <= d.max_width && local.at(d.property) != &d)
            substitute(d, lookup);
    return result;
}

Properties Stylesheet::resolve_in(Target target, unsigned states, float width, const Properties &variables,
                                  const std::function<void(const Value &)> &validate) const
{
    Properties result;
    const auto proximity = ancestry(target);
    for (const auto &r : rules_) {
        if (r.kind == Property::Variable || !applies(r, target, states, width, proximity))
            continue;
        auto value = substitute(r, [&](const std::string &name) -> const Value * {
            const auto it = variables.find(name);
            return it == variables.end() ? nullptr : &it->second;
        });
        if (validate)
            validate(value);
        auto &winner = result[r.property];
        if (!winner.source || rank(*winner.source, proximity) <= rank(r, proximity))
            winner = std::move(value);
    }
    return result;
}

const Declaration *Stylesheet::specified(Target target, std::string_view property, unsigned states, float width) const
{
    const auto parts = ancestry(target);
    const Declaration *winner = nullptr;
    for (const auto &d : rules_)
        if (d.property == property && applies(d, target, states, width, parts) &&
            (!winner || rank(*winner, parts) <= rank(d, parts)))
            winner = &d;
    return winner;
}

Properties Stylesheet::resolve(Target target, unsigned states, float width) const
{
    const auto global = variables(root_selector, 0, width, {});
    return resolve_in(target, states, width, variables(target, states, width, global));
}
} // namespace slidal::theme
