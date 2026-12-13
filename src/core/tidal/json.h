#pragma once

#include <simdjson.h>

#include <concepts>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>

namespace slidal::tidal::json
{

[[nodiscard]] inline std::optional<simdjson::dom::element> field(simdjson::dom::element object,
                                                                 std::string_view key)
{
    simdjson::dom::element value;
    if (object[key].get(value) == simdjson::SUCCESS)
        return value;
    return std::nullopt;
}

[[nodiscard]] inline std::string str(simdjson::dom::element object, std::string_view key,
                                     std::string_view fallback = {})
{
    if (auto value = field(object, key)) {
        std::string_view text;
        if (value->get_string().get(text) == simdjson::SUCCESS)
            return std::string{text};
    }
    return std::string{fallback};
}

[[nodiscard]] inline std::int64_t integer(simdjson::dom::element object, std::string_view key,
                                          std::int64_t fallback = 0)
{
    if (auto value = field(object, key)) {
        std::int64_t number = 0;
        if (value->get_int64().get(number) == simdjson::SUCCESS)
            return number;
        double real = 0;
        if (value->get_double().get(real) == simdjson::SUCCESS)
            return static_cast<std::int64_t>(real);
    }
    return fallback;
}

[[nodiscard]] inline double real(simdjson::dom::element object, std::string_view key,
                                 double fallback = 0.0)
{
    if (auto value = field(object, key)) {
        double number = 0;
        if (value->get_double().get(number) == simdjson::SUCCESS)
            return number;
        std::int64_t integer_value = 0;
        if (value->get_int64().get(integer_value) == simdjson::SUCCESS)
            return static_cast<double>(integer_value);
    }
    return fallback;
}

[[nodiscard]] inline std::optional<bool> optional_boolean(simdjson::dom::element object, std::string_view key)
{
    if (auto value = field(object, key)) {
        bool result = false;
        if (value->get_bool().get(result) == simdjson::SUCCESS)
            return result;
    }
    return std::nullopt;
}

[[nodiscard]] inline bool boolean(simdjson::dom::element object, std::string_view key,
                                  bool fallback = false)
{
    return optional_boolean(object, key).value_or(fallback);
}

[[nodiscard]] inline std::optional<simdjson::dom::array> array(simdjson::dom::element object,
                                                               std::string_view key)
{
    if (auto value = field(object, key)) {
        simdjson::dom::array items;
        if (value->get_array().get(items) == simdjson::SUCCESS)
            return items;
    }
    return std::nullopt;
}

[[nodiscard]] inline std::optional<simdjson::dom::element> first(simdjson::dom::array items)
{
    for (auto item : items)
        return item;
    return std::nullopt;
}

class Writer;

namespace writer_detail
{

inline void comma_if_needed(simdjson::builder::string_builder &b, bool &first)
{
    if (!first)
        b.append_comma();
    first = false;
}

} // namespace writer_detail

class Writer
{
  public:
    Writer(const Writer &) = delete;
    Writer &operator=(const Writer &) = delete;
    Writer(Writer &&) = delete;
    Writer &operator=(Writer &&) = delete;

    void kv(std::string_view key, std::string_view value)
    {
        writer_detail::comma_if_needed(*b_, first_);
        b_->escape_and_append_with_quotes(key);
        b_->append_colon();
        b_->escape_and_append_with_quotes(value);
    }

    template <typename T>
        requires std::integral<T> && (!std::is_same_v<T, char> && !std::is_same_v<T, unsigned char> && !std::is_same_v<T, signed char>)
    void kv(std::string_view key, T number)
    {
        writer_detail::comma_if_needed(*b_, first_);
        b_->escape_and_append_with_quotes(key);
        b_->append_colon();
        b_->append(number);
    }

    template <typename T>
        requires std::floating_point<T>
    void kv(std::string_view key, T number)
    {
        writer_detail::comma_if_needed(*b_, first_);
        b_->escape_and_append_with_quotes(key);
        b_->append_colon();
        b_->append(number);
    }

    template <typename T>
        requires std::integral<T> || std::floating_point<T>
    void kv_if(std::string_view key, bool keep, T value)
    {
        if (!keep)
            return;
        if constexpr (std::is_same_v<T, char> || std::is_same_v<T, unsigned char> || std::is_same_v<T, signed char>)
            kv(key, std::string_view{&value, 1});
        else
            kv(key, value);
    }

    void kv_if(std::string_view key, bool keep, std::string_view value)
    {
        if (keep)
            kv(key, value);
    }

    void kv_null(std::string_view key)
    {
        writer_detail::comma_if_needed(*b_, first_);
        b_->escape_and_append_with_quotes(key);
        b_->append_colon();
        b_->append_null();
    }

    void obj(std::string_view key, std::function<void(Writer &)> body)
    {
        writer_detail::comma_if_needed(*b_, first_);
        b_->escape_and_append_with_quotes(key);
        b_->append_colon();
        b_->start_object();
        Writer child{*b_};
        body(child);
        b_->end_object();
    }

    void arr(std::string_view key, std::function<void(Writer &)> body)
    {
        writer_detail::comma_if_needed(*b_, first_);
        b_->escape_and_append_with_quotes(key);
        b_->append_colon();
        b_->start_array();
        Writer child{*b_};
        body(child);
        b_->end_array();
    }

    void item(int value)
    {
        writer_detail::comma_if_needed(*b_, first_);
        b_->append(value);
    }

    void item(std::string_view value)
    {
        writer_detail::comma_if_needed(*b_, first_);
        b_->escape_and_append_with_quotes(value);
    }

    void obj_item(std::function<void(Writer &)> body)
    {
        writer_detail::comma_if_needed(*b_, first_);
        b_->start_object();
        Writer child{*b_};
        body(child);
        b_->end_object();
    }

    void arr_item(std::function<void(Writer &)> body)
    {
        writer_detail::comma_if_needed(*b_, first_);
        b_->start_array();
        Writer child{*b_};
        body(child);
        b_->end_array();
    }

    template <typename T>
        requires std::integral<T> && (!std::is_same_v<T, char> && !std::is_same_v<T, unsigned char> && !std::is_same_v<T, signed char>)
    void item(T number)
    {
        writer_detail::comma_if_needed(*b_, first_);
        b_->append(number);
    }

    template <typename T>
        requires std::floating_point<T>
    void item(T number)
    {
        writer_detail::comma_if_needed(*b_, first_);
        b_->append(number);
    }

    void item_null()
    {
        writer_detail::comma_if_needed(*b_, first_);
        b_->append_null();
    }

  private:
    friend std::string emit(std::function<void(Writer &)> body);

    explicit Writer(simdjson::builder::string_builder &b) : b_{&b} {}

    simdjson::builder::string_builder *b_;
    bool first_{true};
};

[[nodiscard]] inline std::string emit(std::function<void(Writer &)> body)
{
    simdjson::builder::string_builder b;
    b.start_object();
    Writer w{b};
    body(w);
    b.end_object();
    std::string_view sv;
    b.view().get(sv);
    return std::string{sv};
}

} // namespace slidal::tidal::json
