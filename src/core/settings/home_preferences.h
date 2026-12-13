#pragma once

#include <algorithm>
#include <map>
#include <string>
#include <vector>

namespace slidal
{

struct SectionLayout {
    std::vector<std::string> order;
    std::vector<std::string> hidden;

    bool is_hidden(const std::string &key) const
    {
        return std::find(hidden.begin(), hidden.end(), key) != hidden.end();
    }

    void toggle(const std::string &key)
    {
        if (!std::erase(hidden, key))
            hidden.push_back(key);
    }

    auto rank(const std::string &key) const
    {
        return std::find(order.begin(), order.end(), key) - order.begin();
    }

    void move(const std::vector<std::string> &available, const std::string &from,
              const std::string &to, bool after)
    {
        if (from == to || std::find(available.begin(), available.end(), from) == available.end()
            || std::find(available.begin(), available.end(), to) == available.end())
            return;
        for (const auto &key : available)
            if (std::find(order.begin(), order.end(), key) == order.end())
                order.push_back(key);
        std::erase(order, from);
        auto target = std::find(order.begin(), order.end(), to);
        order.insert(after ? target + 1 : target, from);
    }
};

struct ExplorePreferences : SectionLayout {
    ExplorePreferences() { hidden = {"featured"}; }
};

struct HomePreferences : SectionLayout {
    HomePreferences() { hidden = {"UPLOADS_FOR_PURCHASE"}; }
    std::map<std::string, std::string> hidden_sources;

    void reset_layout()
    {
        order.clear();
        hidden = HomePreferences{}.hidden;
    }

    bool shows(const std::string &key, const std::string &source) const
    {
        return !is_hidden(key) && (source.empty() || !hidden_sources.contains(source));
    }
};

} // namespace slidal
