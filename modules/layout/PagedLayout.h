#pragma once

#include "PagedLayoutResult.h"

namespace editor::layout::v02 {

using data::LayoutIssue;
using data::LayoutIssueKind;
using data::LayoutPage;
using data::PagedLayoutResult;

// Paginate a document snapshot without changing it. Oversized text is reported
// and kept at its original size on a page of its own. Preview can use
// layoutBounds to reach it. Fixed-sheet export must handle the issue before
// writing the document. Other objects may still be laid out.
PagedLayoutResult composeLayout(const data::DocumentSnapshot& document);

} // namespace editor::layout::v02
