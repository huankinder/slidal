// SPDX-FileCopyrightText: 2026 Slidal contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "app-window.h"

#include <memory>
#include <vector>

namespace slidal
{

// Keep indices into the live model so artwork can arrive without rebuilding the timeline.
inline std::shared_ptr<slint::Model<ActivityLine>>
activity_lines(const std::shared_ptr<slint::Model<ActivityRow>> &rows, ActivityFilter filter,
               bool unread_only, int columns, int /* revision */)
{
    std::vector<ActivityLine> lines;
    slint::SharedString month;
    for (std::size_t index = 0; rows && index < rows->row_count(); ++index) {
        const auto row = rows->row_data(index);
        if (!row || (unread_only && !row->unread) ||
            (filter == ActivityFilter::Releases && row->mix) || (filter == ActivityFilter::Mixes && !row->mix))
            continue;

        const bool start_month = lines.empty() || month != row->month;
        if (columns == 2 && !start_month && lines.back().second < 0) {
            lines.back().second = static_cast<int>(index);
            continue;
        }
        month = row->month;
        lines.push_back({start_month ? month : slint::SharedString{}, static_cast<int>(index), -1});
    }
    return std::make_shared<slint::VectorModel<ActivityLine>>(std::move(lines));
}

} // namespace slidal
