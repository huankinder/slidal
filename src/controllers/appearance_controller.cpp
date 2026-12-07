#include "appearance_controller.h"

#include "core/theme/stylesheet.h"
#include <simdjson.h>

#include <algorithm>
#include <charconv>
#include <cmath>
#include <fstream>
#include <limits>
#include <regex>
#include <stdexcept>

namespace slidal
{
namespace
{
using Path = std::filesystem::path;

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

template <typename ImageLoader>
void apply_value(const theme::Declaration &decl, const std::string &text, RowAppearance &row,
                 DockAppearance &dock, ImageLoader &load_image)
{
    try {
        const auto &name = decl.property;
        if (name == "color") {
            row.foreground = color(text);
            row.colored = true;
        } else if (name == "font-size") {
            row.size = number(text, "px");
            if (row.size <= 0)
                throw std::runtime_error("Font size must be positive");
            row.sized = true;
        } else if (name == "background") {
            dock.fill = brush(text);
            dock.filled = true;
        } else if (name == "backdrop-filter") {
            if (!text.starts_with("blur(") || !text.ends_with(')'))
                throw std::runtime_error("Expected blur(length)");
            dock.blur = number(std::string_view(text).substr(5, text.size() - 6), "px");
            if (dock.blur < 0)
                throw std::runtime_error("Blur must be nonnegative");
        } else if (name == "transition-duration") {
            auto ms = number(text, "ms");
            if (ms < 0 || ms >= float(std::numeric_limits<int64_t>::max()))
                throw std::runtime_error("Invalid duration");
            dock.duration = static_cast<int64_t>(ms);
        } else if (name == "transition-timing-function") {
            if (text != "linear" && text != "ease-out")
                throw std::runtime_error("Expected linear or ease-out");
            dock.ease_out_motion = text == "ease-out";
        } else if (name == "background-image") {
            static const std::regex url(R"css(url\("([^"]+)"\))css");
            std::smatch m;
            if (!std::regex_match(text, m, url))
                throw std::runtime_error("Expected url(\"file\")");
            dock.texture = load_image(local_path(decl.file.parent_path(), m[1].str()));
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
    window_->global<ThemeInspector>().on_watch_instance([weak = slint::ComponentWeakHandle<AppWindow>(window_)](int id) {
        return std::make_shared<InspectedInstance>(weak, id);
    });
    view.on_row([this](bool selected, bool hovered, float width, int) {
        return styles(width).rows[(selected ? theme::selected : 0) | (hovered ? theme::hovered : 0)];
    });
    view.on_resized([this](float width) { window_->global<Appearance>().set_dock(styles(width).dock); });
    view.on_surface([this](FeedSurface surface, bool hover, float width, int) {
        const auto &group = styles(width);
        return (surface == FeedSurface::Card ? group.media_cards : group.feed_rows)[hover];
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
        std::map<float, Styles> candidate;
        for (auto width : sheet.breakpoints()) {
            auto &group = candidate[width];
            // Validate shadowed declarations too so an edit cannot leave a
            // broken rule waiting behind a personal override.
            for (const auto &d : sheet.declarations()) {
                if (width > d.max_width)
                    continue;
                RowAppearance row{};
                DockAppearance dock{};
                apply_value(d, sheet.expand(d, d.states, width), row, dock, load_image);
            }
            RowAppearance unused_row{};
            auto props = sheet.resolve(theme::Target::dock, 0, width);
            for (const auto &[_, v] : props)
                apply_value(*v.source, v.text, unused_row, group.dock, load_image);
            group.dock.origin = origin(props);
            for (auto target : {theme::Target::feed_row, theme::Target::media_card}) {
                auto &surfaces = target == theme::Target::feed_row ? group.feed_rows : group.media_cards;
                for (unsigned hover = 0; hover < surfaces.size(); ++hover) {
                    const auto values = sheet.resolve(target, hover ? theme::hovered : 0, width);
                    if (const auto it = values.find("background"); it != values.end()) {
                        surfaces[hover].filled = true;
                        surfaces[hover].fill = brush(it->second.text);
                        surfaces[hover].origin = origin(values);
                    }
                }
            }
            for (unsigned state = 0; state < group.rows.size(); ++state) {
                auto row_props = sheet.resolve(theme::Target::title, state, width);
                for (const auto &[_, v] : row_props)
                    apply_value(*v.source, v.text, group.rows[state], group.dock, load_image);
                group.rows[state].origin = origin(row_props);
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
        active_ = dependencies;
        view.set_dock(styles(view.get_window_width()).dock);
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
