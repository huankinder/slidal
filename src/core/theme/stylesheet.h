#pragma once

#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace slidal::theme
{
enum class Target { root,
                    title,
                    dock, feed_row, media_card };
enum State { selected = 1,
             hovered = 2 };

struct Declaration {
    Target target;
    unsigned states;
    float max_width;
    unsigned layer;
    std::string property, value, selector;
    std::filesystem::path file;
    size_t line, column;
    std::string location() const;
};

struct Value {
    std::string text;
    const Declaration *source;
};

using Properties = std::map<std::string, Value>;

class Stylesheet
{
  public:
    void append(std::string text, const std::filesystem::path &file, unsigned layer);
    Properties resolve(Target target, unsigned states, float width) const;
    std::vector<float> breakpoints() const;
    const std::vector<Declaration> &declarations() const { return rules_; }
    std::string expand(const Declaration &, unsigned states, float width) const;

  private:
    std::vector<Declaration> rules_;
};
} // namespace slidal::theme
