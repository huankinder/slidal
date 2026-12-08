#pragma once
#include "registry.h"

#include <filesystem>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace slidal::theme
{
std::string path_utf8(const std::filesystem::path &path);

// Interned selector from the generated registry.
using Target = std::string_view;

struct Declaration {
    Target target;
    unsigned states;
    float max_width;
    unsigned layer;
    Property kind;
    std::string property;
    std::string value;
    std::string selector;
    std::filesystem::path file;
    size_t line;
    size_t column;
    std::string location() const;
    std::string diagnostic(std::string_view message) const;
};

struct Value {
    std::string text;
    const Declaration *source{};
    std::vector<const Declaration *> variables;
    auto operator<=>(const Value &) const = default;
};

using Properties = std::map<std::string, Value>;

class Stylesheet
{
  public:
    void append(std::string text, const std::filesystem::path &file, unsigned layer);
    Properties resolve(Target target, unsigned states, float width) const;
    const Declaration *specified(Target target, std::string_view property, unsigned states, float width) const;
    std::vector<float> breakpoints() const;

    const std::vector<Declaration> &declarations() const
    {
        return rules_;
    }

    // A scope computes its own variables before passing their values on to its children.
    Properties variables(Target target, unsigned states, float width, const Properties &inherited) const;
    Properties resolve_in(Target target, unsigned states, float width, const Properties &variables,
                          const std::function<void(const Value &)> &validate = {}) const;
    unsigned relevant_states(Target target) const;

  private:
    std::vector<Declaration> rules_;
};
} // namespace slidal::theme
