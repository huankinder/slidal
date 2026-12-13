#include "collaboration.h"

#include "../uuid.h"
#include "json.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <format>

namespace slidal::tidal
{

std::string collaborator_share_body(std::string_view playlist_id, std::string_view expires_at)
{
    return json::emit([&](json::Writer &writer) {
        writer.obj("data", [&](json::Writer &data) {
            data.kv("type", "shares");
            data.obj("attributes", [&](json::Writer &attributes) {
                attributes.kv("role", "COLLABORATOR");
                attributes.arr("accessModes", [](json::Writer &modes) { modes.item("VOUCHER"); });
                attributes.kv("expiresAt", expires_at);
                attributes.kv("maxUses", 1);
            });
            data.obj("relationships", [&](json::Writer &relationships) {
                relationships.obj("sharedResources", [&](json::Writer &shared) {
                    shared.arr("data", [&](json::Writer &resources) {
                        resources.obj_item([&](json::Writer &reference) {
                            reference.kv("type", "playlists");
                            reference.kv("id", playlist_id);
                        });
                    });
                });
            });
        });
    });
}

std::string saved_share_body(std::string_view share_id)
{
    return json::emit([&](json::Writer &writer) {
        writer.obj("data", [&](json::Writer &data) {
            data.kv("type", "savedShares");
            data.obj("relationships", [&](json::Writer &relationships) {
                relationships.obj("share", [&](json::Writer &share) {
                    share.obj("data", [&](json::Writer &reference) {
                        reference.kv("type", "shares");
                        reference.kv("id", share_id);
                    });
                });
            });
        });
    });
}

std::string share_expiry_iso(int days)
{
    const auto expiry = std::chrono::floor<std::chrono::seconds>(
        std::chrono::system_clock::now() + std::chrono::hours{24 * std::clamp(days, 1, 365)});
    return std::format("{:%Y-%m-%dT%H:%M:%SZ}", expiry);
}

std::string playlist_invite_link(std::string_view playlist_id, std::string_view code)
{
    return "https://tidal.com/playlist/" + std::string{playlist_id} + "/invite?code=" + std::string{code};
}

std::string extract_invite_code(std::string_view text)
{
    constexpr std::string_view code_prefix = "code=";
    for (std::size_t start = 0; start + code_prefix.size() <= text.size(); ++start) {
        if (text.compare(start, code_prefix.size(), code_prefix) == 0) {
            const auto code = text.substr(start + code_prefix.size(), uuid_text_length);
            if (is_uuid(code))
                return std::string{code};
        }
    }

    std::string last;
    for (std::size_t start = 0; start + uuid_text_length <= text.size(); ++start) {
        const auto candidate = text.substr(start, uuid_text_length);
        if (!is_uuid(candidate))
            continue;
        last = candidate;
        start += uuid_text_length - 1;
    }
    if (!last.empty())
        return last;

    std::size_t begin = 0;
    std::size_t end = text.size();
    while (begin < end && std::isspace(static_cast<unsigned char>(text[begin])))
        ++begin;
    while (end > begin && std::isspace(static_cast<unsigned char>(text[end - 1])))
        --end;
    return std::string{text.substr(begin, end - begin)};
}

} // namespace slidal::tidal
