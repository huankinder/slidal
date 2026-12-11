#pragma once

#include "app-window.h"

namespace slidal
{
std::shared_ptr<slint::Model<SearchGroup>> group_search_results(const SearchResultsView &view);
} // namespace slidal
