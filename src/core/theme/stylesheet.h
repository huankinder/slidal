#pragma once
#include "registry.h"

#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace slidal::theme
{
// Interned selector from the generated registry.
using Target = std::string_view;

struct Declaration {
    Target target;
    unsigned states;
    float max_width;
    unsigned layer;
    Property kind;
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
