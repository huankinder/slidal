#pragma once

#include <string>
#include <vector>

namespace slidal
{

struct SidebarPreferences {
    bool library_open{true};
    bool classic_library_open{true};
    std::vector<std::string> order;
    std::vector<std::string> hidden;
};

} // namespace slidal
