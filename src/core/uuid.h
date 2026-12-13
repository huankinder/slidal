#pragma once

#include <string_view>

namespace slidal
{

inline constexpr std::size_t uuid_text_length = 36;

[[nodiscard]] constexpr bool is_uuid(std::string_view text)
{
    if (text.size() != uuid_text_length)
        return false;
    for (std::size_t index = 0; index < text.size(); ++index) {
        const char ch = text[index];
        if (index == 8 || index == 13 || index == 18 || index == 23) {
            if (ch != '-')
                return false;
        } else if (!((ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f') || (ch >= 'A' && ch <= 'F'))) {
            return false;
        }
    }
    return true;
}

}
