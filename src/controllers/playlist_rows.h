#pragma once

#include "app-window.h"

#include <iterator>
#include <optional>
#include <utility>
#include <vector>

namespace slidal
{

class PlaylistRows final : public slint::Model<Song>
{
  public:
    explicit PlaylistRows(std::vector<Song> rows = {}) : rows_(std::move(rows))
    {
        for (size_t i = 0; i < rows_.size(); ++i)
            rows_[i].order = static_cast<int>(i);
    }

    size_t row_count() const override { return rows_.size(); }

    const std::vector<Song> &rows() const { return rows_; }

    std::optional<Song> row_data(size_t index) const override
    {
        return index < rows_.size() ? std::optional{rows_[index]} : std::nullopt;
    }

    void set_row_data(size_t index, const Song &row) override
    {
        if (index < rows_.size()) {
            rows_[index] = row;
            notify_row_changed(index);
        }
    }

    void set_vector(std::vector<Song> rows)
    {
        rows_ = std::move(rows);
        notify_reset();
    }

    void append(std::vector<Song> page)
    {
        if (page.empty())
            return;
        const auto first = rows_.size();
        rows_.insert(rows_.end(), std::make_move_iterator(page.begin()), std::make_move_iterator(page.end()));
        notify_row_added(first, page.size());
    }

  private:
    std::vector<Song> rows_;
};

} // namespace slidal
