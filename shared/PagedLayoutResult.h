#pragma once

#include "LayoutResult.h"

#include <QRectF>
#include <QString>
#include <QTextLayout>
#include <memory>
#include <vector>

namespace editor::data {

// All rectangles and QTextLine positions are local to the paper on this page.
// The page index is its zero-based position in PagedLayoutResult::pages.
struct LayoutPage {
    QRectF pageRect;
    QRectF contentRect;
    std::vector<ContainerLayout> containers;
    std::vector<TextFragment> textFragments;
    std::vector<ImageLayout> images;
    // Includes the paper and any preserved oversized text outside it.
    QRectF layoutBounds;
};

enum class LayoutIssueKind {
    InvalidPage,
    ContainerDoesNotFit,
    ImageDoesNotFit,
    MissingImage,
    TextRowDoesNotFit,
    PageLimitExceeded
};

struct LayoutIssue {
    LayoutIssueKind kind;
    ContainerId containerId;
    QString reason;
    std::optional<TextRange> sourceRange;
};

struct PagedLayoutResult {
    quint64 documentRevision = 0;
    std::vector<LayoutPage> pages;
    // TextFragment::layoutIndex addresses this shared pool, across all pages.
    std::vector<std::shared_ptr<const QTextLayout>> textLayouts;
    std::vector<LayoutIssue> issues;
};

} // namespace editor::data
