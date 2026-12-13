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
#include <sstream>
#include <stdexcept>

namespace slidal
{
namespace
{
using Path = std::filesystem::path;
using theme::path_utf8;
constexpr unsigned preview_layer = 2;

std::string qualified_selector(std::string_view role, unsigned states)
{
    std::string result(role);
    result.insert(role.substr(0, role.find(' ')).size(), theme::state_names(states));
    return result;
}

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
    entry.preview_hover = spec.preview & theme::state_bit("hover");
    entry.preview_selected = spec.preview & theme::state_bit("selected");
    entry.states = slint::SharedString{theme::state_names(spec.states)};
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
        if (c >= 'A' && c <= 'Z')
            c = char(c - 'A' + 'a');
    return result;
}

// Slint releases this handle when the inspected item leaves the live tree.
// Defer the notification until Slint has finished destroying that subtree.
class InspectedInstance final : public slint::VectorModel<int>
{
  public:
    InspectedInstance(slint::ComponentWeakHandle<AppWindow> window, int id)
        : slint::VectorModel<int>({id}), window_(std::move(window)), id_(id)
    {
    }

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
        throw std::runtime_error("Cannot read " + path_utf8(path));
    std::string bytes{std::istreambuf_iterator<char>(in), {}};
    if (in.bad())
        throw std::runtime_error("Error reading " + path_utf8(path));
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
        throw std::runtime_error("File is outside " + path_utf8(base));
    return file;
}

std::string quoted_json(std::string_view text)
{
    simdjson::builder::string_builder builder;
    builder.escape_and_append_with_quotes(text);
    return std::string{builder.view().value()};
}

std::string selected_config(simdjson::dom::object config, std::string_view stylesheet)
{
    std::string result = "{\n";
    for (auto field : config) {
        if (field.key != "stylesheet")
            result += "  " + quoted_json(field.key) + ": " + simdjson::to_string(field.value) + ",\n";
    }
    return result + "  \"stylesheet\": " + (stylesheet.empty() ? "null" : quoted_json(stylesheet)) + "\n}\n";
}

void save_config(const Path &path, const std::string &contents)
{
    std::filesystem::create_directories(path.parent_path());
    Path staging = path;
    staging += ".tmp-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
    if (!std::filesystem::create_directory(staging))
        throw std::runtime_error("Cannot prepare to save " + path_utf8(path));
    const Path temporary = staging / path.filename();
    std::error_code ignored;
    try {
        std::ofstream out;
        out.exceptions(std::ios::failbit | std::ios::badbit);
        out.open(temporary, std::ios::binary | std::ios::trunc);
        out.write(contents.data(), static_cast<std::streamsize>(contents.size()));
        out.close();
        std::filesystem::rename(temporary, path);
    } catch (const std::exception &) {
        std::filesystem::remove(temporary, ignored);
        std::filesystem::remove(staging, ignored);
        throw std::runtime_error("Cannot save " + path_utf8(path));
    }
    std::filesystem::remove(staging, ignored);
}

slint::SharedString value_for_editor(const theme::Declaration &decl, const Path &directory)
{
    const std::string_view value(decl.value);
    if ((decl.kind == theme::Property::Image || decl.kind == theme::Property::LocalImage ||
         decl.kind == theme::Property::Variable) &&
        value.starts_with("url(\"") && value.ends_with("\")") && value.size() > 7 &&
        decl.file.parent_path() != directory) {
        const auto asset = decl.file.parent_path() / std::filesystem::u8path(value.substr(5, value.size() - 7));
        const auto path = asset.lexically_normal().lexically_relative(directory).generic_u8string();
        if (!path.empty()) {
            std::string css = "url(\"";
            css.append(reinterpret_cast<const char *>(path.data()), path.size());
            return slint::SharedString{css + "\")"};
        }
    }
    return slint::SharedString{value};
}

struct EditorNumberFormat {
    std::string_view unit;
    std::string_view hint;
    bool blur = false;
};

EditorNumberFormat editor_number_format(theme::Property kind)
{
    using enum theme::Property;
    switch (kind) {
    case Metric:
        return {"px", "Pixels, zero or greater (e.g. 2 or 2px)"};
    case FontSize:
    case TextSize:
        return {"px", "Pixels, greater than zero (e.g. 14 or 14px)"};
    case Duration:
    case Time:
        return {"ms", "Milliseconds, zero or greater (e.g. 150 or 150ms)"};
    case BackdropFilter:
        return {"px", "Blur radius in pixels (e.g. 8 or blur(8px))", true};
    default:
        return {};
    }
}

std::string editor_css_value(theme::Property kind, std::string_view draft)
{
    const auto format = editor_number_format(kind);
    auto first = draft.find_first_not_of(" \t\r\n");
    if (first == draft.npos)
        return {};
    draft = draft.substr(first, draft.find_last_not_of(" \t\r\n") - first + 1);
    if (format.unit.empty())
        return std::string(draft);

    auto amount = draft;
    if (format.blur && amount.starts_with("blur(") && amount.ends_with(')'))
        amount = amount.substr(5, amount.size() - 6);
    if (amount.ends_with(format.unit))
        amount.remove_suffix(format.unit.size());

    float numeric_value{};
    const auto [end, error] = std::from_chars(amount.data(), amount.data() + amount.size(), numeric_value);
    if (amount.empty() || error != std::errc{} || end != amount.data() + amount.size() || !std::isfinite(numeric_value))
        return std::string(draft);

    std::string css(amount);
    css += format.unit;
    return format.blur ? "blur(" + css + ")" : css;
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
    if (text == "transparent")
        return {};
    if (!text.starts_with('#') || (text.size() != 7 && text.size() != 9))
        throw std::runtime_error("Expected #RRGGBB or #RRGGBBAA");
    uint32_t rgba{};
    auto [end, error] = std::from_chars(text.data() + 1, text.data() + text.size(), rgba, 16);
    if (error != std::errc{} || end != text.data() + text.size())
        throw std::runtime_error("Invalid hex color");
    const auto argb = text.size() == 7 ? rgba | 0xff000000u : (rgba >> 8) | (rgba << 24);
    return slint::Color::from_argb_encoded(argb);
}

std::vector<std::string> arguments(std::string_view text)
{
    std::vector<std::string> result;
    size_t start = 0;
    int depth = 0;
    for (size_t i = 0; i <= text.size(); ++i) {
        if (i == text.size() || (text[i] == ',' && depth == 0)) {
            auto part = text.substr(start, i - start);
            auto first = part.find_first_not_of(" \t\r\n");
            if (first == part.npos)
                throw std::runtime_error("Empty gradient argument");
            result.emplace_back(part.substr(first, part.find_last_not_of(" \t\r\n") - first + 1));
            start = i + 1;
        } else if (text[i] == '(') {
            ++depth;
        } else if (text[i] == ')' && --depth < 0) {
            throw std::runtime_error("Unexpected closing parenthesis");
        }
    }
    if (depth != 0)
        throw std::runtime_error("Unclosed gradient argument");
    return result;
}

std::vector<slint::private_api::GradientStop> gradient_stops(const std::vector<std::string> &parts)
{
    if (parts.size() < 3)
        throw std::runtime_error("Expected at least two gradient stops");
    std::vector<slint::private_api::GradientStop> stops;
    std::vector<float> positions;
    for (size_t i = 1; i < parts.size(); ++i) {
        auto sep = parts[i].find_first_of(" \r\n\t");
        auto offset = sep == std::string::npos
                          ? -1.f
                          : number(parts[i].substr(parts[i].find_first_not_of(" \t\r\n", sep)), "%") / 100;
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
    return stops;
}

slint::Brush brush(const std::string &text)
{
    if (!text.starts_with("linear-gradient("))
        return color(text);
    if (text.back() != ')')
        throw std::runtime_error("Unclosed linear gradient");
    const auto parts = arguments(std::string_view(text).substr(16, text.size() - 17));
    const auto stops = gradient_stops(parts);
    return slint::private_api::LinearGradientBrush(number(parts.front(), "deg"), stops.data(), int(stops.size()));
}

float gradient_coordinate(std::string_view word, bool horizontal)
{
    if (word == "center")
        return 0.5f;
    if (word == (horizontal ? "left" : "top"))
        return 0;
    if (word == (horizontal ? "right" : "bottom"))
        return 1;
    return number(word, "%") / 100;
}

std::shared_ptr<slint::Model<ThemeRadialLayer>> radial_layers(const std::string &expression)
{
    std::vector<ThemeRadialLayer> layers;
    if (expression != "none") {
        for (const auto &item : arguments(expression)) {
            if (!item.starts_with("radial-gradient(") || !item.ends_with(')'))
                throw std::runtime_error("Expected radial-gradient(ellipse at left top, color, color)");
            const auto parts = arguments(std::string_view(item).substr(16, item.size() - 17));
            std::istringstream position(parts.front());
            std::string shape, at, x, y, extra;
            if (!(position >> shape >> at >> x >> y) || position >> extra || at != "at" ||
                (shape != "ellipse" && shape != "circle"))
                throw std::runtime_error("Expected ellipse or circle at a two-coordinate position");
            if (x == "top" || x == "bottom" || y == "left" || y == "right")
                std::swap(x, y);
            ThemeRadialLayer layer{};
            layer.x = gradient_coordinate(x, true);
            layer.y = gradient_coordinate(y, false);
            layer.circle = shape == "circle";
            std::vector<ThemeGradientStop> stops;
            for (const auto &stop : gradient_stops(parts))
                stops.push_back({.ink = slint::Color::from_argb_uint8(stop.color.alpha, stop.color.red, stop.color.green, stop.color.blue),
                                 .offset = stop.position});
            layer.stops = std::make_shared<slint::VectorModel<ThemeGradientStop>>(std::move(stops));
            layers.push_back(std::move(layer));
        }
    }
    std::reverse(layers.begin(), layers.end());
    return std::make_shared<slint::VectorModel<ThemeRadialLayer>>(std::move(layers));
}

slint::Brush radial_brush(const ThemeRadialLayer &layer, float width, float height)
{
    std::vector<slint::private_api::GradientStop> stops;
    for (size_t i = 0; layer.stops && i < layer.stops->row_count(); ++i) {
        if (auto stop = layer.stops->row_data(i))
            stops.push_back({stop->ink, stop->offset});
    }
    if (stops.empty())
        return {};
    using namespace slint::cbindgen_private::types;
    const auto shape = layer.circle ? RADIAL_GRADIENT_SHAPE_CIRCLE : RADIAL_GRADIENT_SHAPE_ELLIPSE;
    return slint::private_api::RadialGradientBrush(stops.data(), int(stops.size()), layer.x * width, layer.y * height, shape);
}

std::string source_location(const theme::Declaration &decl)
{
    if (decl.layer == preview_layer)
        return decl.selector + "   inspector preview   line " + std::to_string(decl.line);
    return decl.selector + (decl.layer == 0 ? "   shared   " : "   personal   ") + decl.location();
}

std::string origin(const theme::Properties &props)
{
    std::string result;
    for (const auto &[name, value] : props) {
        if (!result.empty())
            result += '\n';
        result += name + ": " + value.text + "   " + source_location(*value.source);
        for (const auto *variable : value.variables)
            result += "\n    " + variable->property + " = " + variable->value + "   " + source_location(*variable);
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
    case Layers:
        result.layers = radial_layers(text);
        break;
    case Time:
        result.number = number(text, "ms");
        if (result.number < 0 || result.number >= float(std::numeric_limits<int64_t>::max()))
            throw std::runtime_error("Invalid duration");
        break;
    case Paint:
        result.paint = brush(text);
        break;
    case Order:
        result.number = number(text, "");
        if (result.number != std::trunc(result.number) || result.number < -32768 || result.number > 32767)
            throw std::runtime_error("Expected an integer order from -32768 to 32767");
        break;
    case Ink:
        result.ink = color(text);
        break;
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
#define THEME_VALUE(method, id, syntax)                                                                                \
    case theme::Property::id:                                                                                          \
        options = syntax;                                                                                              \
        break;
#include "core/theme/value-types.def"
#undef THEME_VALUE
        default:
            throw std::runtime_error("Unknown style value type");
        }
        bool valid = false;
        while (!options.empty()) {
            const auto split = options.find(" | ");
            if (options.substr(0, split) == text) {
                valid = true;
                break;
            }
            if (split == options.npos)
                break;
            options.remove_prefix(split + 3);
        }
        if (!valid)
            throw std::runtime_error("Unsupported keyword " + text);
        result.text = std::string_view(text);
    }
    }
    return result;
}

// Keep one decoded image per sheet. Slint clips the appropriate region for each named tile.
void tile_images(const std::string &text, const Path &directory, const theme::Declaration &decl,
                 auto &load_image, auto &values)
{
    if (text == "none")
        return;
    for (const auto &sheet : arguments(text)) {
        if (!sheet.starts_with("sheet(") || !sheet.ends_with(')'))
            throw std::runtime_error("Expected sheet(quoted file, columns, rows, page keys...)");
        const auto parts = arguments(std::string_view{sheet}.substr(6, sheet.size() - 7));
        if (parts.size() < 4 || parts[0].size() < 3 || parts[0].front() != '"' || parts[0].back() != '"')
            throw std::runtime_error("Missing tile image or page keys");
        const auto dimension = [](const std::string &s) {
            const auto value = number(s, "");
            if (value < 1 || value > 256 || value != std::trunc(value))
                throw std::runtime_error("Expected a sheet dimension between 1 and 256");
            return static_cast<int>(value);
        };
        const int columns = dimension(parts[1]);
        const int rows = dimension(parts[2]);
        if (parts.size() - 3 > static_cast<std::size_t>(columns * rows))
            throw std::runtime_error("Too many keys for the tile sheet");
        const auto path = local_path(directory, parts[0].substr(1, parts[0].size() - 2));
        if (!std::filesystem::exists(path))
            continue;
        const auto image = load_image(path);
        const int width = static_cast<int>(image.size().width) / columns;
        const int height = static_cast<int>(image.size().height) / rows;
        if (width < 1 || height < 1)
            throw std::runtime_error("Tile image is smaller than the sheet dimensions");
        for (int i = 0; i < static_cast<int>(parts.size()) - 3; ++i) {
            const auto &key = parts[i + 3];
            if (key == "-")
                continue;
            auto &tile = values[decl.property + "/" + key];
            tile.present = true;
            tile.bitmap = image;
            tile.clip_x = i % columns * width;
            tile.clip_y = i / columns * height;
            tile.clip_width = width;
            tile.clip_height = height;
            tile.origin = std::string_view{decl.location()};
        }
    }
}

template <typename Computed, typename ImageLoader>
void apply_value(const theme::Value &value, Computed &computed, ImageLoader &load_image, const Path &preview_directory)
{
    const auto &decl = *value.source;
    if (value.text == "initial")
        return;
    const bool uses_palette = value.text.find("artwork(") != std::string::npos &&
        (decl.kind == theme::Property::Color || decl.kind == theme::Property::Ink ||
         decl.kind == theme::Property::Background || decl.kind == theme::Property::Paint || decl.kind == theme::Property::Layers);
    auto &style = computed.appearance;
    try {
        static const auto fallback = theme::artwork_palette({});
        std::string resolved;
        if (uses_palette) {
            computed.artwork_values.push_back({decl.property, decl.kind, value.text});
            resolved = theme::resolve_artwork_colors(value.text, fallback, fallback, &computed.sources);
        }
        const auto &text = uses_palette ? resolved : value.text;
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
        } else if (decl.kind == theme::Property::Image || decl.kind == theme::Property::LocalImage ||
                   decl.kind == theme::Property::TileArt) {
            const auto &source = value.variables.empty() ? decl.file : value.variables.back()->file;
            if (source.empty() && preview_directory.empty())
                throw std::runtime_error("A theme directory is required for relative image URLs");
            auto directory = source.empty() ? preview_directory : source.parent_path();
            if (decl.kind == theme::Property::TileArt) {
                tile_images(text, directory, decl, load_image, computed.values);
                return;
            }
            static const std::regex url(R"css(url\("([^"]+)"\))css");
            std::smatch m;
            if (!std::regex_match(text, m, url))
                throw std::runtime_error("Expected url(\"file\")");
            auto image = load_image(local_path(directory, m[1].str()));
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
        std::string message = decl.diagnostic(error.what());
        for (const auto *variable : value.variables)
            message += "\n    " + variable->property + " from " + variable->selector + " at " + variable->location();
        throw std::runtime_error(message);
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
    window_->global<SongColumns>().on_arrange([](const std::shared_ptr<slint::Model<TrackColumnSlot>> &input,
                                               bool resizable, float extent, float gap) {
        std::vector<TrackColumnSlot> columns;
        columns.reserve(input->row_count());
        for (size_t i = 0; i < input->row_count(); ++i)
            if (auto slot = input->row_data(i); slot && slot->shown)
                columns.push_back(*slot);
        std::stable_sort(columns.begin(), columns.end(), [](const auto &a, const auto &b) {
            return a.order < b.order;
        });
        if (resizable && !columns.empty()) {
            float available = extent - gap * static_cast<float>(columns.size() - 1);
            float minimum_total = 0;
            int total_weight = 0;
            std::vector<size_t> flexible;
            for (size_t i = 0; i < columns.size(); ++i) {
                auto &slot = columns[i];
                slot.resize_with = -1;
                if (slot.fixed_width >= 0) {
                    available -= slot.fixed_width;
                } else {
                    if (!flexible.empty())
                        columns[flexible.back()].resize_with = static_cast<int>(i);
                    flexible.push_back(i);
                    minimum_total += slot.minimum;
                    total_weight += slot.stretch;
                }
            }
            // Reserve the most constrained columns first. Remaining columns keep their saved proportions.
            available = std::max(0.f, available);
            const float scale = minimum_total > available ? available / minimum_total : 1.f;
            std::ranges::sort(flexible, [&](size_t a, size_t b) {
                return columns[a].minimum * columns[b].stretch > columns[b].minimum * columns[a].stretch;
            });
            for (size_t i : flexible) {
                auto &slot = columns[i];
                slot.minimum *= scale;
                slot.fixed_width = std::max(slot.minimum, available * slot.stretch / total_weight);
                available -= slot.fixed_width;
                total_weight -= slot.stretch;
            }
        }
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
    window_->global<ThemeInspector>().on_watch_instance(
        [weak = slint::ComponentWeakHandle<AppWindow>(window_)](int id) {
            return std::make_shared<InspectedInstance>(weak, id);
        });
    inspector.on_focus_shell([weak = slint::ComponentWeakHandle<AppWindow>(window_)] {
        // Preview and Copy leave keyboard input with the open property editor.
        if (auto window = weak.lock(); window && (*window)->global<ThemeInspector>().get_edit_target().empty())
            (*window)->invoke_focus_shell();
    });
    inspector.on_state_names([](int state) {
        return slint::SharedString{theme::state_names(state)};
    });
    inspector.on_qualify([](const slint::SharedString &role, int states) {
        return slint::SharedString{qualified_selector(role, states)};
    });
    inspector.on_edit_properties([](const slint::SharedString &role, const slint::SharedString &query) {
        std::vector<EditorProperty> choices;
        if (const auto *part = theme::find_target(role)) {
            const auto filter = fold_case(query);
            for (const auto &prop : part->properties) {
                if (prop.name.find(filter) != std::string_view::npos ||
                    (prop.kind == theme::Property::Variable && filter.starts_with("--"))) {
                    auto name = prop.kind == theme::Property::Variable && part->property(query) == &prop
                                    ? std::string_view(query)
                                    : prop.name;
                    const auto format = editor_number_format(prop.kind);
                    const auto hint = format.hint.empty() ? prop.syntax : format.hint;
                    choices.push_back({.name = slint::SharedString{name}, .syntax = slint::SharedString{hint}});
                }
            }
        }
        return std::make_shared<slint::VectorModel<EditorProperty>>(std::move(choices));
    });
    inspector.on_edit_states([](const slint::SharedString &role, const slint::SharedString &key) {
        std::vector<EditorState> choices;
        if (const auto *part = theme::find_target(role)) {
            const auto *prop = part->property(key);
            for (const auto &state : theme::state_registry())
                if ((prop ? prop->states : part->states) & state.bit)
                    choices.push_back({.bit = int(state.bit), .name = slint::SharedString{state.name}});
        }
        return std::make_shared<slint::VectorModel<EditorState>>(std::move(choices));
    });
    inspector.on_file_value([this](const slint::SharedString &role, int state, const slint::SharedString &key) {
        auto *d = files_.sheet.specified(role, key, state, window_->global<Appearance>().get_window_width());
        return d ? value_for_editor(*d, files_.editor_directory) : slint::SharedString{};
    });
    inspector.on_preview([this](const slint::SharedString &role, int states, const slint::SharedString &key,
                                const slint::SharedString &value) {
        return slint::SharedString{preview_rule(role, states, key, value)};
    });
    inspector.on_discard_preview([this] {
        discard_preview();
    });
    view.on_style([this](const slint::SharedString &selector, int state, int parent, float width, int) {
        if (const auto *computed = computed_style(selector, parent, state, width))
            return computed->appearance;
        ResolvedAppearance fallback{};
        fallback.origin = "Built-in appearance";
        return fallback;
    });
    auto &style = window_->global<Style>();
    style.on_radial_brush(radial_brush);
    style.on_child_scope([this](int parent, const slint::SharedString &selector, int state, float width, int) {
        const auto *entry = styles(width).lookup(selector, parent, state);
        return entry ? entry->scope : parent;
    });
    style.on_value([this](const slint::SharedString &selector, const slint::SharedString &key, int state, int parent,
                          float width, int) {
        if (const auto *computed = computed_style(selector, parent, state, width)) {
            const auto &values = computed->values;
            if (auto it = values.find(std::string_view(key)); it != values.end())
                return it->second;
        }
        return StyleValue{};
    });
    window_->global<SettingsView>().on_filter_themes([](const auto &installed, const auto &builtins,
                                                        const slint::SharedString &query) {
        std::vector<ThemeItem> matches;
        const auto contains = [&](const slint::SharedString &text) {
            return std::string_view{text.to_lowercase()}.find(std::string_view{query}) != std::string_view::npos;
        };
        for (const auto &items : {installed, builtins}) {
            if (!items)
                continue;
            for (std::size_t i = 0; i < items->row_count(); ++i) {
                if (auto item = items->row_data(i); item &&
                    (contains(item->title) || contains(item->description) || contains(item->author)))
                    matches.push_back(std::move(*item));
            }
        }
        return std::make_shared<slint::VectorModel<ThemeItem>>(std::move(matches));
    });
    window_->global<SettingsView>().on_select_theme([this](ThemeKind kind, const slint::SharedString &stylesheet) {
        if (directory_.empty() || reload(std::string_view{stylesheet})) {
            if (stylesheet.empty())
                window_->global<Theme>().set_kind(kind);
        }
    });
    if (directory_.empty())
        return;
    files_.editor_directory = directory_ / "themes";
    reload();
    timer_.start(slint::TimerMode::Repeated, std::chrono::milliseconds(300), [this, next_scan = std::chrono::steady_clock::time_point{}]() mutable {
        auto changed = [](const auto &f) {
            return stamp(f.first) != f.second;
        };
        if (std::any_of(watched_.begin(), watched_.end(), changed))
            reload();
        else if (std::any_of(preview_dependencies_.begin(), preview_dependencies_.end(), changed))
            refresh_preview();
        if (window_->global<Navigation>().get_page() == NavPage::Settings && std::chrono::steady_clock::now() >= next_scan) {
            refresh_theme_list();
            next_scan = std::chrono::steady_clock::now() + std::chrono::seconds(1);
        }
    });
}

const AppearanceController::ScopedStyle *AppearanceController::Styles::lookup(std::string_view selector, int parent,
                                                                              unsigned state) const
{
    const auto mask = relevant.find(selector);
    if (mask == relevant.end())
        return nullptr;
    auto it = entries.find({selector, parent, state & mask->second});
    return it == entries.end() ? nullptr : &it->second;
}

const AppearanceController::Styles &AppearanceController::styles(float width) const
{
    static const Styles defaults{};
    const auto &active = preview_ ? preview_->styles : files_.styles;
    auto at = active.lower_bound(width);
    return at == active.end() ? defaults : at->second;
}

void AppearanceController::PaletteCache::update(const slint::Image &image, float weight)
{
    if (image == cover && weight == area_weight)
        return;
    cover = image;
    area_weight = weight;
    const auto palette = theme::artwork_palette(image, weight);
    if (palette != colors) {
        colors = palette;
        ++generation;
    }
}

const AppearanceController::ComputedStyle *AppearanceController::computed_style(std::string_view role, int parent,
                                                                                unsigned state, float width)
{
    const auto &active = styles(width);
    const auto *entry = active.lookup(role, parent, state);
    if (!entry)
        return nullptr;
    auto &computed = entry->style;
    if (computed.artwork_values.empty())
        return &computed;

    // Only subscribe to the cover(s) referenced by this role's declarations.
    if (computed.sources.player)
        player_palette_.update(window_->global<Player>().get_cover(), active.artwork_area_weight);
    if (computed.sources.album)
        album_palette_.update(window_->global<AlbumView>().get_cover(), active.artwork_area_weight);
    if ((computed.sources.player && computed.player_generation != player_palette_.generation)
        || (computed.sources.album && computed.album_generation != album_palette_.generation)) {
        for (const auto &binding : computed.artwork_values) {
            const auto text = theme::resolve_artwork_colors(binding.expression, player_palette_.colors, album_palette_.colors);
            if (binding.kind == theme::Property::Color) {
                computed.appearance.foreground = color(text);
            } else if (binding.kind == theme::Property::Background) {
                computed.appearance.fill = brush(text);
            } else {
                auto &slot = computed.values.at(binding.name);
                auto updated = decode_binding(binding.kind, text);
                updated.origin = slot.origin;
                slot = std::move(updated);
            }
        }
        computed.player_generation = player_palette_.generation;
        computed.album_generation = album_palette_.generation;
    }
    return &computed;
}

slint::Image AppearanceController::load_image(const Path &path, Images &images, Files &dependencies)
{
    dependencies.try_emplace(path, stamp(path));
    if (auto it = images.find(path); it != images.end())
        return it->second;
    auto bytes = read_file(path);
    auto image = slint::Image::load_from_data({reinterpret_cast<const uint8_t *>(bytes.data()), bytes.size()},
                                              path.extension().string().substr(1));
    if (!image.size().width)
        throw std::runtime_error("Cannot decode " + path_utf8(path));
    return images.emplace(path, std::move(image)).first->second;
}

void AppearanceController::publish()
{
    auto &view = window_->global<Appearance>();
    window_->global<Style>().set_active(preview_.has_value() || !files_.sheet.declarations().empty());
    view.set_revision(view.get_revision() == INT_MAX ? 0 : view.get_revision() + 1);
}

AppearanceController::CompiledStyles AppearanceController::compile_preview(const std::string &rule,
                                                                           Files &dependencies) const
{
    auto combined = files_.sheet;
    combined.append(rule, {}, preview_layer);
    Images images;
    return compile(combined, [&](const Path &path) {
        if (auto it = files_.images.find(path); it != files_.images.end())
            return it->second;
        return load_image(path, images, dependencies);
    }, files_.editor_directory);
}

std::string AppearanceController::preview_rule(std::string_view role, unsigned states, std::string_view property,
                                               std::string_view value)
{
    auto &inspector = window_->global<ThemeInspector>();
    if (!inspector.get_opened() || std::string_view(inspector.get_edit_target()) != role)
        return "Choose Edit CSS on this target to preview a rule.";
    const auto *target = theme::find_target(role);
    const auto *prop = target ? target->property(property) : nullptr;
    if (!prop)
        return "Choose a registered property for this selector.";
    if (states & ~prop->states)
        return "This property does not support the selected state.";
    if (value.find_first_of(";{}") != value.npos)
        return "Enter one CSS value in the value field.";
    const auto css_value = editor_css_value(prop->kind, value);
    const auto rule =
        qualified_selector(role, states) + " {\n    " + std::string(property) + ": " + css_value + ";\n}";
    if (preview_ && preview_->rule == rule && inspector.get_preview_warning().empty())
        return {};
    try {
        Files dependencies;
        auto styles = compile_preview(rule, dependencies);
        preview_.emplace(Preview{rule, std::move(styles)});
        preview_dependencies_ = std::move(dependencies);
        inspector.set_applied_rule(slint::SharedString{rule});
        inspector.set_preview_warning("");
        publish();
        return {};
    } catch (const std::exception &error) {
        return error.what();
    }
}

void AppearanceController::refresh_preview()
{
    if (!preview_)
        return;
    Files dependencies;
    try {
        preview_->styles = compile_preview(preview_->rule, dependencies);
        window_->global<ThemeInspector>().set_preview_warning("");
        publish();
    } catch (const std::exception &error) {
        window_->global<ThemeInspector>().set_preview_warning(
            slint::SharedString{std::string("Keeping the last valid preview. ") + error.what()});
        for (const auto &[path, _] : preview_dependencies_)
            dependencies.try_emplace(path, stamp(path));
    }
    preview_dependencies_ = std::move(dependencies);
}

void AppearanceController::discard_preview()
{
    if (!preview_)
        return;
    preview_.reset();
    preview_dependencies_.clear();
    auto &inspector = window_->global<ThemeInspector>();
    inspector.set_applied_rule("");
    inspector.set_preview_warning("");
    publish();
}

AppearanceController::CompiledStyles
AppearanceController::compile(const theme::Stylesheet &sheet,
                              const std::function<slint::Image(const Path &)> &load_image, const Path &preview_directory)
{
    std::set<theme::Target> declared, has_parent;
    for (const auto &decl : sheet.declarations())
        declared.insert(decl.target);
    for (const auto &part : theme::registry()) {
        for (const auto &child : part.children)
            has_parent.insert(child.selector);
        if (!part.base.empty())
            has_parent.insert(part.base);
    }
    const bool scoped_variables =
        std::any_of(sheet.declarations().begin(), sheet.declarations().end(), [](const auto &d) {
            return d.kind == theme::Property::Variable && d.target != theme::root_selector;
        });
    CompiledStyles candidate;
    for (auto width : sheet.breakpoints()) {
        auto &group = candidate[width];
        // IDs denote distinct inherited values and provenance, never individual mounted rows.
        std::map<theme::Properties, int> environments;
        std::vector<const theme::Properties *> by_id;
        auto intern = [&](theme::Properties vars) {
            auto [it, added] = environments.try_emplace(std::move(vars), static_cast<int>(by_id.size()));
            if (added)
                by_id.push_back(&it->first);
            return it->second;
        };
        intern(sheet.variables(theme::root_selector, 0, width, {}));
        // A part can share its owner's states, have its own, or supply a base-only layout measurement.
        // Keeping those constraints prevents validating impossible combinations of scoped tokens.
        using Visit = std::tuple<theme::Target, int, unsigned, unsigned>;
        std::vector<Visit> pending;
        for (const auto &part : theme::registry()) {
            if (part.selector == theme::root_selector)
                continue;
            if (!scoped_variables || !has_parent.contains(part.selector))
                pending.emplace_back(part.selector, 0, 0, 0);
            for (auto base = &part; base; base = theme::find_target(base->base))
                if (declared.contains(base->selector)) {
                    group.relevant.emplace(part.selector, sheet.relevant_states(part.selector));
                    break;
                }
        }
        std::set<Visit> visited;
        while (!pending.empty()) {
            auto visit = pending.back();
            pending.pop_back();
            if (!visited.insert(visit).second)
                continue;
            auto [role, parent, fixed, fixed_values] = visit;
            const auto *part = theme::find_target(role);
            const auto relevant = group.relevant.find(role);
            const unsigned mask = relevant == group.relevant.end() ? 0 : relevant->second;
            const unsigned free = mask & ~fixed;
            // Enumerate only flags actually mentioned by this theme on this role.
            for (unsigned variant = free;; variant = (variant - 1) & free) {
                const unsigned state = variant | (fixed_values & mask);
                int scope = parent;
                if (relevant != group.relevant.end()) {
                    auto [it, fresh] = group.entries.try_emplace({role, parent, state});
                    auto &entry = it->second;
                    if (fresh) {
                        entry.scope = intern(sheet.variables(role, state, width, *by_id[parent]));
                        auto props =
                            sheet.resolve_in(role, state, width, *by_id[entry.scope], [&](const theme::Value &value) {
                                ComputedStyle scratch{};
                                apply_value(value, scratch, load_image, preview_directory);
                            });
                        for (const auto &[_, v] : props)
                            apply_value(v, entry.style, load_image, preview_directory);
                        entry.style.appearance.origin = origin(props);
                    }
                    scope = entry.scope;
                }
                for (auto base = scoped_variables ? part : nullptr; base; base = theme::find_target(base->base)) {
                    for (const auto &child : base->children) {
                        if (child.state == theme::ChildState::Owner)
                            pending.emplace_back(child.selector, scope, fixed | mask, fixed_values | state);
                        else if (child.state == theme::ChildState::Base)
                            pending.emplace_back(child.selector, scope, ~0u, 0);
                        else
                            pending.emplace_back(child.selector, scope, 0, 0);
                    }
                }
                if (variant == 0)
                    break;
            }
        }
        // Read the resolved scalar here. Looking it up through Slint during painting would
        // recursively resolve the window's own artwork-dependent background.
        if (const auto *window = group.lookup(".app-window", 0, 0)) {
            const auto &values = window->style.values;
            if (const auto setting = values.find("artwork-area-weight"); setting != values.end())
                group.artwork_area_weight = setting->second.number;
        }
    }
    return candidate;
}

void AppearanceController::read_theme_metadata(const Path &relative_folder, ThemeItem &item)
{
    try {
        const auto folder = local_path(directory_, path_utf8(relative_folder));
        const auto manifest = local_path(folder, "theme.json");
        theme_metadata_[manifest] = stamp(manifest);
        if (!std::filesystem::is_regular_file(manifest))
            return;

        simdjson::dom::parser parser;
        const auto bytes = read_file(manifest);
        simdjson::dom::element metadata;
        if (parser.parse(bytes).get(metadata) || !metadata.is_object())
            return;
        auto field = [&](const char *key) {
            std::string_view text;
            if (metadata[key].get(text))
                return std::string_view{};
            return text;
        };
        if (const auto name = field("name"); !name.empty())
            item.title = slint::SharedString{name};
        item.description = slint::SharedString{field("description")};
        item.author = slint::SharedString{field("author")};
        if (const auto preview = field("preview"); !preview.empty()) {
            const auto path = local_path(folder, preview);
            theme_metadata_[path] = stamp(path);
            if (std::filesystem::is_regular_file(path) && path.has_extension()) {
                Images images;
                item.preview_image = load_image(path, images, theme_metadata_);
            }
        }
    } catch (const std::exception &) {
        // Optional metadata must never prevent a stylesheet from being selected.
    }
}

void AppearanceController::refresh_theme_list()
{
    auto &settings = window_->global<SettingsView>();
    const auto active = std::string{settings.get_active_stylesheet()};
    std::vector<std::string> paths;
    std::error_code ec;
    const auto base = directory_ / "themes";
    for (std::filesystem::directory_iterator it(base, ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code entry_error;
        const auto css = it->path() / "theme.css";
        if (std::filesystem::is_regular_file(css, entry_error))
            paths.push_back(path_utf8(css.lexically_relative(directory_)));
    }
    if (!active.empty() && std::find(paths.begin(), paths.end(), active) == paths.end())
        paths.push_back(active);
    std::sort(paths.begin(), paths.end());
    if (paths == listed_themes_ && std::all_of(theme_metadata_.begin(), theme_metadata_.end(),
            [](const auto &file) { return stamp(file.first) == file.second; }))
        return;
    theme_metadata_.clear();
    std::vector<ThemeItem> items;
    for (const auto &path : paths) {
        const auto css = std::filesystem::u8path(path);
        const auto folder = css.parent_path().filename();
        ThemeItem item{};
        item.title = path_utf8(css.filename() == "theme.css" && !folder.empty() ? folder : css.stem());
        item.stylesheet = path;
        if (css.filename() == "theme.css" && !folder.empty())
            read_theme_metadata(css.parent_path(), item);
        items.push_back(std::move(item));
    }
    settings.set_installed_themes(std::make_shared<slint::VectorModel<ThemeItem>>(std::move(items)));
    listed_themes_ = std::move(paths);
}

bool AppearanceController::reload(std::optional<std::string_view> selection)
{
    Files dependencies;
    auto &view = window_->global<Appearance>();
    auto track = [&](const Path &file) {
        dependencies.try_emplace(file, stamp(file));
    };
    try {
        theme::Stylesheet sheet;
        auto config_path = directory_ / "appearance.json";
        track(config_path);
        std::optional<Path> shared, personal = directory_ / "themes" / "user.css";
        bool optional_personal = true;
        std::optional<std::string> new_config;
        {
            simdjson::dom::parser parser;
            simdjson::dom::element config;
            const auto body = std::filesystem::exists(config_path) ? read_file(config_path) : R"({"version":1})";
            auto err = parser.parse(body).get(config);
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
            optional_personal = !reference("overrides", personal);
            if (selection) {
                if (!selection->empty())
                    shared = local_path(directory_, *selection);
                const auto old = config["stylesheet"];
                std::string_view previous;
                const bool same = selection->empty()
                    ? old.error() == simdjson::NO_SUCH_FIELD || old.is_null()
                    : !old.get(previous) && previous == *selection;
                if (!same)
                    new_config = selected_config(config.get_object().value(), *selection);
            } else {
                reference("stylesheet", shared);
            }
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
        Images images;
        auto candidate = compile(sheet, [&](const Path &path) {
            return load_image(path, images, dependencies);
        });
        std::string status = shared ? path_utf8(*shared) : "Built-in theme";
        if (personal && std::filesystem::exists(*personal))
            status += "\n" + path_utf8(*personal);
        if (std::any_of(dependencies.begin(), dependencies.end(), [](const auto &f) {
                return stamp(f.first) != f.second;
            })) {
            // A save raced this load. Retry on the next tick with the old UI intact.
            if (selection)
                throw std::runtime_error("Theme files changed during selection. Please try again.");
            watched_ = std::move(dependencies);
            watched_.insert(active_.begin(), active_.end());
            return false;
        }
        if (new_config) {
            save_config(config_path, *new_config);
            dependencies[config_path] = stamp(config_path);
        }
        files_ = {std::move(sheet), std::move(candidate), std::move(images),
                  personal ? personal->parent_path() : directory_ / "themes"};
        active_ = dependencies;
        if (selection && preview_)
            discard_preview();
        else if (preview_)
            refresh_preview();
        else
            publish();
        view.set_status(slint::SharedString{status});
        const auto active = shared ? path_utf8(shared->lexically_relative(std::filesystem::weakly_canonical(directory_))) : std::string{};
        window_->global<SettingsView>().set_active_stylesheet(slint::SharedString{active});
        refresh_theme_list();
    } catch (const std::exception &e) {
        const slint::SharedString message{std::string("Reload failed · ") + e.what()};
        view.set_status(message);
        if (selection) {
            window_->global<Notifier>().invoke_show(message, NotificationSeverity::Error);
            return false;
        }
        for (const auto &[file, _] : active_)
            track(file);
        watched_ = std::move(dependencies);
        return false;
    }
    watched_ = std::move(dependencies);
    return true;
}
} // namespace slidal
