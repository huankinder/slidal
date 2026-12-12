#pragma once

#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace slidal
{

inline bool is_library_layout_choice(std::string_view layout)
{
    return layout == "no-heading" || layout == "quiet-heading" || layout == "flyout";
}

struct SidebarPreferences {
    bool library_open{true};
    bool classic_library_open{true};
    std::vector<std::string> order;
    std::vector<std::string> hidden;
    std::map<std::string, std::string> library_layouts;
};

} // namespace slidal
