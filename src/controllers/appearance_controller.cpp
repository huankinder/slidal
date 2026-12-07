#include "appearance_controller.h"

#include "core/theme/stylesheet.h"
#include <simdjson.h>

#include <algorithm>
#include <charconv>
#include <cmath>
#include <fstream>
#include <limits>
#include <regex>
#include <set>
#include <stdexcept>

namespace slidal
{
namespace
{
using Path = std::filesystem::path;

ThemeCoverage coverage_entry(const theme::TargetSpec &spec)
{
    ThemeCoverage entry{};
    entry.selector = spec.selector;
    entry.status = spec.status;
    entry.source = spec.source;
    entry.access = spec.access;
    entry.pending = spec.pending;
    entry.styleable = !spec.properties.empty();
    entry.property_count = static_cast<int>(spec.properties.size());
    entry.preview_hover = spec.preview & theme::hovered;
    entry.preview_selected = spec.preview & theme::selected;
    if (spec.states & theme::hovered) entry.states = ":hover";
    if (spec.states & theme::selected) entry.states += entry.states.empty() ? ":selected" : ", :selected";
    for (const auto &prop : spec.properties) {
        std::string label = std::string(prop.name) + " (" + std::string(prop.syntax) + ")";
        if (spec.states && !prop.states)
            label += " [base state]";
        if (!entry.properties.empty()) {
            entry.properties += ", ";
            entry.bindings += "\n";
        }
        entry.properties += label;
        entry.bindings += label + " · " + std::string(prop.binding);
    }
    return entry;
}

std::string fold_case(std::string_view text)
{
    std::string result(text);
    for (char &c : result)
        if (c >= 'A' && c <= 'Z') c = char(c - 'A' + 'a');
    return result;
}

// Slint releases this handle when the inspected item leaves the live tree.
// Defer the notification until Slint has finished destroying that subtree.
class InspectedInstance final : public slint::VectorModel<int>
{
  public:
    InspectedInstance(slint::ComponentWeakHandle<AppWindow> window, int id)
        : slint::VectorModel<int>({id}), window_(std::move(window)), id_(id) {}

    ~InspectedInstance() override
    {
        slint::Timer::single_shot(std::chrono::milliseconds(0), [window = window_, id = id_] {
            if (auto ui = window.lock()) {
                auto &inspector = (*ui)->global<ThemeInspector>();
                if (inspector.get_target() == id)
                    inspector.invoke_release_target();
            }
        });
    }

  private:
    slint::ComponentWeakHandle<AppWindow> window_;
    int id_;
};

std::string read_file(const Path &path)
{
    std::ifstream in(path, std::ios::binary);
    if (!in)
        throw std::runtime_error("Cannot read " + path.string());
    std::string bytes{std::istreambuf_iterator<char>(in), {}};
    if (in.bad())
        throw std::runtime_error("Error reading " + path.string());
    return bytes;
}

Path local_path(const Path &directory, std::string_view reference)
{
    const Path relative = std::filesystem::u8path(reference);
    if (relative.empty() || relative.has_root_path())
        throw std::runtime_error("Expected a relative file path");
    const auto base = std::filesystem::weakly_canonical(directory);
    const auto file = std::filesystem::weakly_canonical(base / relative);
    const auto sub = file.lexically_relative(base);
    if (sub.empty() || sub == "." || *sub.begin() == "..")
        throw std::runtime_error("File is outside " + base.string());
    return file;
}

float number(std::string_view text, std::string_view unit)
{
    if (!text.ends_with(unit))
        throw std::runtime_error("Expected a number in " + std::string(unit));
    text.remove_suffix(unit.size());
    float result{};
    auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), result);
    if (error != std::errc{} || end != text.data() + text.size() || !std::isfinite(result))
        throw std::runtime_error("Invalid number");
    return result;
}

slint::Color color(std::string_view text)
{
    if (!text.starts_with('#') || (text.size() != 7 && text.size() != 9))
        throw std::runtime_error("Expected #RRGGBB or #RRGGBBAA");
    uint32_t rgba{};
    auto [end, error] = std::from_chars(text.data() + 1, text.data() + text.size(), rgba, 16);
    if (error != std::errc{} || end != text.data() + text.size())
        throw std::runtime_error("Invalid hex color");
    const auto argb = text.size() == 7 ? rgba | 0xff000000u : (rgba >> 8) | (rgba << 24);
    return slint::Color::from_argb_encoded(argb);
}

// Slint 1.19's C++ generator uses this same stop/brush constructor.
slint::Brush brush(const std::string &text)
{
    if (!text.starts_with("linear-gradient("))
        return color(text);
    if (text.back() != ')')
        throw std::runtime_error("Unclosed linear-gradient");
    auto args = std::string_view(text).substr(16, text.size() - 17);
    std::vector<std::string> parts;
    for (;;) {
        auto comma = args.find(',');
        auto part = args.substr(0, comma);
        auto begin = part.find_first_not_of(" \t\r\n");
        if (begin == part.npos)
            throw std::runtime_error("Empty gradient argument");
        parts.emplace_back(part.substr(begin, part.find_last_not_of(" \t\r\n") - begin + 1));
        if (comma == args.npos)
            break;
        args.remove_prefix(comma + 1);
    }
    if (parts.size() < 3)
        throw std::runtime_error("Expected an angle and at least two color stops");
    auto angle = number(parts.front(), "deg");
    std::vector<slint::private_api::GradientStop> stops;
    std::vector<float> positions;
    for (size_t i = 1; i < parts.size(); ++i) {
        auto sep = parts[i].find_first_of(" \r\n\t");
        auto offset = sep == std::string::npos ? -1.f : number(parts[i].substr(parts[i].find_first_not_of(" \t\r\n", sep)), "%") / 100;
        if (sep != std::string::npos && (offset < 0 || offset > 1))
            throw std::runtime_error("Invalid gradient stop position");
        stops.push_back({color(parts[i].substr(0, sep)), offset});
        positions.push_back(offset);
    }
    if (positions.front() < 0)
        positions.front() = 0;
    if (positions.back() < 0)
        positions.back() = 1;
    size_t previous = 0;
    stops.front().position = positions.front();
    for (size_t i = 1; i < stops.size(); ++i) {
        if (positions[i] < 0)
            continue;
        if (positions[i] < positions[previous])
            throw std::runtime_error("Gradient stops must be ordered");
        for (size_t j = previous + 1; j <= i; ++j)
            stops[j].position = std::lerp(positions[previous], positions[i], float(j - previous) / float(i - previous));
        previous = i;
    }
    return slint::private_api::LinearGradientBrush(angle, stops.data(), static_cast<int>(stops.size()));
}

std::string origin(const theme::Properties &props)
{
    std::string result;
    for (const auto &[name, value] : props) {
        if (!result.empty())
            result += '\n';
        result += name + ": " + value.text + "   " + value.source->selector + "   " + value.source->location();
    }
    return result.empty() ? "Built-in appearance" : result;
}

StyleValue decode_binding(theme::Property kind, const std::string &text)
{
    using enum theme::Property;
    StyleValue result{};
    result.present = true;
    switch (kind) {
    case Metric:
    case TextSize:
        result.number = number(text, "px");
        if (result.number < 0 || (kind == TextSize && result.number == 0))
            throw std::runtime_error("Length is outside the supported range");
        break;
    case Opacity:
    case Weight:
    case Stretch:
        result.number = number(text, "");
        if (result.number < 0 || (kind == Opacity && result.number > 1) ||
            (kind != Opacity && (result.number != std::trunc(result.number) || result.number > 2147483520.f)) ||
            (kind == Weight && (result.number < 1 || result.number > 1000)))
            throw std::runtime_error("Number is outside the supported range");
        break;
    case Paint: result.paint = brush(text); break;
    case Order:
        result.number = number(text, "");
        if (result.number != std::trunc(result.number) || result.number < -32768 || result.number > 32767)
            throw std::runtime_error("Expected an integer order from -32768 to 32767");
        break;
    case Ink: result.ink = color(text); break;
    case Family:
        if (text.size() < 3 || text.front() != '"' || text.back() != '"')
            throw std::runtime_error("Expected a quoted font family");
        result.text = std::string_view(text).substr(1, text.size() - 2);
        break;
    case Shown:
        if (text != "visible" && text != "hidden")
            throw std::runtime_error("Expected visible or hidden");
        result.number = text == "visible";
        break;
    default: {
        // The same alternatives are published by the registry to the inspector.
        std::string_view options;
        switch (kind) {
#define THEME_VALUE(method, id, syntax) case theme::Property::id: options = syntax; break;
#include "core/theme/value-types.def"
#undef THEME_VALUE
        default: throw std::runtime_error("Unknown style value type");
        }
        bool valid = false;
        while (!options.empty()) {
            const auto split = options.find(" | ");
            if (options.substr(0, split) == text) { valid = true; break; }
            if (split == options.npos) break;
            options.remove_prefix(split + 3);
        }
        if (!valid)
            throw std::runtime_error("Unsupported keyword " + text);
        result.text = std::string_view(text);
    }
    }
    return result;
}

template <typename Computed, typename ImageLoader>
void apply_value(const theme::Declaration &decl, const std::string &text, Computed &computed, ImageLoader &load_image)
{
    auto &style = computed.appearance;
    try {
        if (decl.kind == theme::Property::Color) {
            style.foreground = color(text);
            style.colored = true;
        } else if (decl.kind == theme::Property::FontSize) {
            style.size = number(text, "px");
            if (style.size <= 0)
                throw std::runtime_error("Font size must be positive");
            style.sized = true;
        } else if (decl.kind == theme::Property::Background) {
            style.fill = brush(text);
            style.filled = true;
        } else if (decl.kind == theme::Property::BackdropFilter) {
            if (!text.starts_with("blur(") || !text.ends_with(')'))
                throw std::runtime_error("Expected blur(length)");
            style.blur = number(std::string_view(text).substr(5, text.size() - 6), "px");
            if (style.blur < 0)
                throw std::runtime_error("Blur must be nonnegative");
        } else if (decl.kind == theme::Property::Duration) {
            auto ms = number(text, "ms");
            if (ms < 0 || ms >= float(std::numeric_limits<int64_t>::max()))
                throw std::runtime_error("Invalid duration");
            style.duration = static_cast<int64_t>(ms);
        } else if (decl.kind == theme::Property::Timing) {
            if (text != "linear" && text != "ease-out")
                throw std::runtime_error("Expected linear or ease-out");
            style.ease_out_motion = text == "ease-out";
        } else if (decl.kind == theme::Property::Image || decl.kind == theme::Property::LocalImage) {
            static const std::regex url(R"css(url\("([^"]+)"\))css");
            std::smatch m;
            if (!std::regex_match(text, m, url))
                throw std::runtime_error("Expected url(\"file\")");
            auto image = load_image(local_path(decl.file.parent_path(), m[1].str()));
            if (decl.kind == theme::Property::Image) {
                style.texture = image;
            } else {
                auto &value = computed.values[decl.property];
                value.present = true;
                value.bitmap = image;
                value.origin = std::string_view(decl.location());
            }
        } else if (decl.target != theme::root_selector) {
            auto &value = computed.values[decl.property];
            value = decode_binding(decl.kind, text);
            value.origin = std::string_view(decl.location());
        }
    } catch (const std::exception &error) {
        throw std::runtime_error(decl.location() + " " + error.what());
    }
}
} // namespace

AppearanceController::Stamp AppearanceController::stamp(const Path &path)
{
    std::error_code ec;
    auto modified = std::filesystem::last_write_time(path, ec);
    return {modified, std::filesystem::file_size(path, ec)};
}

AppearanceController::AppearanceController(slint::ComponentHandle<AppWindow> window, Path directory)
    : window_(std::move(window)), directory_(std::move(directory))
{
    auto &view = window_->global<Appearance>();
    auto &inspector = window_->global<ThemeInspector>();
    window_->global<SongColumns>().on_arrange([](const std::shared_ptr<slint::Model<TrackColumnSlot>> &input) {
        std::vector<TrackColumnSlot> columns;
        columns.reserve(input->row_count());
        for (size_t i = 0; i < input->row_count(); ++i)
            if (auto slot = input->row_data(i); slot && slot->shown)
                columns.push_back(*slot);
        std::stable_sort(columns.begin(), columns.end(), [](const auto &a, const auto &b) { return a.order < b.order; });
        return std::make_shared<slint::VectorModel<TrackColumnSlot>>(std::move(columns));
    });
    inspector.on_describe([](const slint::SharedString &selector) {
        const auto *spec = theme::find_target(selector);
        return spec ? coverage_entry(*spec) : ThemeCoverage{};
    });
    inspector.on_search_coverage([](const slint::SharedString &query) {
        std::vector<slint::SharedString> results;
        const auto needle = fold_case(query);
        for (const auto &spec : theme::registry()) {
            if (needle.empty() || spec.selector.find(needle) != std::string_view::npos ||
                fold_case(spec.status).find(needle) != std::string::npos ||
                fold_case(spec.source).find(needle) != std::string::npos)
                results.emplace_back(spec.selector);
        }
        return std::make_shared<slint::VectorModel<slint::SharedString>>(std::move(results));
    });
    window_->global<ThemeInspector>().on_watch_instance([weak = slint::ComponentWeakHandle<AppWindow>(window_)](int id) {
        return std::make_shared<InspectedInstance>(weak, id);
    });
    view.on_style([this](const slint::SharedString &selector, bool selected, bool hovered, float width, int) {
        const auto &group = styles(width);
        const auto it = group.find(std::string_view(selector));
        if (it != group.end())
            return it->second[(selected ? theme::selected : 0) | (hovered ? theme::hovered : 0)].appearance;
        ResolvedAppearance fallback{};
        fallback.origin = "Built-in appearance";
        return fallback;
    });
    window_->global<Style>().on_value([this](const slint::SharedString &selector, const slint::SharedString &key,
                                           int state, float width, int) {
        const auto &group = styles(width);
        const auto target = group.find(std::string_view(selector));
        if (target != group.end() && state >= 0 && size_t(state) < target->second.size()) {
            const auto &values = target->second[state].values;
            if (auto it = values.find(std::string_view(key)); it != values.end())
                return it->second;
        }
        return StyleValue{};
    });
    if (directory_.empty())
        return;
    reload();
    timer_.start(slint::TimerMode::Repeated, std::chrono::milliseconds(300), [this] {
        if (std::any_of(watched_.begin(), watched_.end(), [](const auto &f) { return stamp(f.first) != f.second; }))
            reload();
    });
}

const AppearanceController::Styles &AppearanceController::styles(float width) const
{
    static const Styles defaults{};
    auto at = styles_.lower_bound(width);
    return at == styles_.end() ? defaults : at->second;
}

void AppearanceController::reload()
{
    Files dependencies;
    auto &view = window_->global<Appearance>();
    auto track = [&](const Path &file) { dependencies.try_emplace(file, stamp(file)); };
    try {
        theme::Stylesheet sheet;
        auto config_path = directory_ / "appearance.json";
        track(config_path);
        std::optional<Path> shared, personal = directory_ / "themes" / "user.css";
        bool optional_personal = true;
        if (std::filesystem::exists(config_path)) {
            simdjson::dom::parser parser;
            simdjson::dom::element config;
            auto err = parser.parse(read_file(config_path)).get(config);
            if (err || !config.is_object())
                throw std::runtime_error("appearance.json: invalid JSON object");
            int64_t version{};
            if (config["version"].get(version) || version != 1)
                throw std::runtime_error("appearance.json: expected version 1");
            auto reference = [&](const char *key, std::optional<Path> &path) {
                auto field = config[key];
                if (field.error() == simdjson::NO_SUCH_FIELD)
                    return false;
                simdjson::dom::element element;
                if (field.get(element))
                    throw std::runtime_error(std::string("Invalid ") + key);
                path.reset();
                if (!element.is_null()) {
                    std::string_view name;
                    if (element.get(name))
                        throw std::runtime_error(std::string(key) + " must be a path or null");
                    path = local_path(directory_, name);
                }
                return true;
            };
            reference("stylesheet", shared);
            optional_personal = !reference("overrides", personal);
        }
        auto add = [&](const std::optional<Path> &path, unsigned layer, bool optional) {
            if (!path)
                return;
            track(*path);
            if (!optional || std::filesystem::exists(*path))
                sheet.append(read_file(*path), *path, layer);
        };
        add(shared, 0, false);
        add(personal, 1, optional_personal);
        std::map<Path, slint::Image> images;
        auto load_image = [&](const Path &path) {
            track(path);
            if (!images.contains(path)) {
                auto bytes = read_file(path);
                auto image = slint::Image::load_from_data(
                    {reinterpret_cast<const uint8_t *>(bytes.data()), bytes.size()}, path.extension().string().substr(1));
                if (!image.size().width)
                    throw std::runtime_error("Cannot decode " + path.string());
                images.emplace(path, std::move(image));
            }
            return images.at(path);
        };
        std::set<theme::Target> targets;
        for (const auto &decl : sheet.declarations())
            if (decl.target != theme::root_selector)
                targets.insert(decl.target);
        const auto declared = targets;
        for (const auto &entry : theme::registry())
            for (auto base = entry.base; !base.empty(); base = theme::find_target(base)->base)
                if (declared.contains(base)) { targets.insert(entry.selector); break; }
        std::map<float, Styles> candidate;
        for (auto width : sheet.breakpoints()) {
            auto &group = candidate[width];
            // Validate shadowed values before publishing any part of the new theme.
            for (const auto &decl : sheet.declarations()) {
                if (width <= decl.max_width) {
                    ComputedStyle scratch{};
                    apply_value(decl, sheet.expand(decl, decl.states, width), scratch, load_image);
                }
            }
            for (auto target : targets) {
                auto &variants = group[target];
                for (unsigned state = 0; state < variants.size(); ++state) {
                    const auto props = sheet.resolve(target, state, width);
                    for (const auto &[_, v] : props)
                        apply_value(*v.source, v.text, variants[state], load_image);
                    variants[state].appearance.origin = origin(props);
                }
            }
        }
        std::string status = shared ? shared->string() : "Built-in theme";
        if (personal && std::filesystem::exists(*personal))
            status += "\n" + personal->string();
        if (std::any_of(dependencies.begin(), dependencies.end(), [](const auto &f) { return stamp(f.first) != f.second; })) {
            // A save raced this load. Retry on the next tick with the old UI intact.
            watched_ = std::move(dependencies);
            watched_.insert(active_.begin(), active_.end());
            return;
        }
        styles_.swap(candidate);
        window_->global<Style>().set_active(!targets.empty());
        active_ = dependencies;
        view.set_revision(view.get_revision() == INT_MAX ? 0 : view.get_revision() + 1);
        view.set_status(slint::SharedString{status});
    } catch (const std::exception &e) {
        view.set_status(slint::SharedString{std::string("Reload failed · ") + e.what()});
        for (const auto &[file, _] : active_)
            track(file);
    }
    watched_ = std::move(dependencies);
}
} // namespace slidal
