#pragma once

#include <date.h>

#include <algorithm>
#include <charconv>
#include <chrono>
#include <locale>
#include <sstream>
#include <string_view>

namespace slidal::tidal
{

inline std::chrono::seconds retry_after(std::string_view header, std::chrono::system_clock::time_point now)
{
    using namespace std::chrono;
    if (header.empty())
        return seconds{2};
    seconds::rep count = 0;
    const auto end = header.data() + header.size();
    const auto number = std::from_chars(header.data(), end, count);
    if (number.ec == std::errc{} && number.ptr == end && count >= 0)
        return std::max(seconds{1}, seconds{count});

    date::sys_seconds deadline;
    std::istringstream input{std::string{header}};
    input.imbue(std::locale::classic());
    date::from_stream(input, "%a, %d %b %Y %T GMT", deadline);
    return input.fail() ? seconds{2} : std::max(seconds{1}, ceil<seconds>(deadline - now));
}

} // namespace slidal::tidal
