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
    Parser(std::string text, const std::filesystem::path &file, unsigned layer,
           std::vector<Declaration> &rules)
        : text_(std::move(text)), file_(file), layer_(layer), rules_(rules) {}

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
        auto [line, col] = position(offset);
        throw std::runtime_error(file_.string() + ":" + std::to_string(line) + ":" + std::to_string(col) + " " + std::string(message));
    }
    void space() { cursor_ = std::min(text_.find_first_not_of(" \r\n\t", cursor_), text_.size()); }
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
                rules_.push_back({matched.target.selector, matched.states, max_width, layer_, spec->kind, property, value, selector, file_, line, col});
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

bool matches(const Declaration &d, Target target, unsigned states, float width)
{
    return d.target == target && (states & d.states) == d.states && width <= d.max_width;
}
auto priority(const Declaration &d)
{
    return std::pair{d.layer, std::popcount(d.states)};
}
} // namespace

std::string Declaration::location() const
{
    return file.string() + ":" + std::to_string(line) + ":" + std::to_string(column);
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
std::string Stylesheet::expand(const Declaration &d, unsigned states, float width) const
{
    std::set<std::string> seen;
    auto text = d.value;
    while (text.starts_with("var(") && text.ends_with(')')) {
        auto args = std::string_view(text).substr(4, text.size() - 5);
        auto comma = args.find(',');
        auto name = trim(args.substr(0, comma));
        if (!seen.insert(name).second)
            throw std::runtime_error(d.location() + " variable cycle at " + name);
        const Declaration *winner = nullptr;
        for (const auto &r : rules_)
            if (matches(r, root_selector, states, width) && r.property == name && (!winner || priority(*winner) <= priority(r)))
                winner = &r;
        if (winner)
            text = winner->value;
        else if (comma != args.npos)
            text = trim(args.substr(comma + 1));
        else
            throw std::runtime_error(d.location() + " undefined variable " + name);
    }
    return text;
}
Properties Stylesheet::resolve(Target target, unsigned states, float width) const
{
    Properties result;
    std::map<Target, int> proximity;
    int depth = 0;
    for (auto part = find_target(target); part; part = part->base.empty() ? nullptr : find_target(part->base))
        proximity.emplace(part->selector, depth--);
    auto rank = [&](const Declaration &d) {
        return std::tuple{d.layer, proximity.at(d.target), std::popcount(d.states)};
    };
    for (const auto &r : rules_) {
        if (!proximity.contains(r.target) || (states & r.states) != r.states || width > r.max_width)
            continue;
        if (r.target != target) {
            const auto *prop = find_target(r.target)->property(r.property);
            const auto *local = find_target(target)->property(r.property);
            if (!prop->contextual || !local || local->kind != prop->kind)
                continue;
        }
        auto &v = result[r.property];
        if (!v.source || rank(*v.source) <= rank(r))
            v = {expand(r, states, width), &r};
    }
    return result;
}
} // namespace slidal::theme
