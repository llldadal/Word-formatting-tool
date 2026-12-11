#pragma once

#include "PagedLayout.h"

#include <cmath>

namespace editor::ui {

inline constexpr qreal pageGap = 24.0;

inline QPointF pageOffset(const layout::v02::PagedLayoutResult& result, std::size_t page)
{
    return {0, (result.pages.front().pageRect.height() + pageGap) * static_cast<qreal>(page)};
}

inline QRectF canvasPageRect(const layout::v02::PagedLayoutResult& result, std::size_t page)
{
    return result.pages[page].pageRect.translated(pageOffset(result, page));
}

inline std::optional<std::size_t> pageAt(const layout::v02::PagedLayoutResult& result, QPointF point)
{
    if (result.pages.empty() || !std::isfinite(point.y()) || point.y() < 0)
        return std::nullopt;
    const auto stride = result.pages.front().pageRect.height() + pageGap;
    const auto page = std::floor(point.y() / stride);
    if (page >= static_cast<qreal>(result.pages.size()))
        return std::nullopt;
    const auto index = static_cast<std::size_t>(page);
    return canvasPageRect(result, index).contains(point) ? std::optional<std::size_t>(index) : std::nullopt;
}

} // namespace editor::ui
