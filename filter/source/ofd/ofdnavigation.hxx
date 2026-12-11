/* This file is part of the LibreOffice project.
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/. */

#pragma once

#include <filter/ofd/OfdPackage.hxx>

#include <sal/saldllapi.h>
#include <sal/types.h>

#include <com/sun/star/lang/XComponent.hpp>
#include <com/sun/star/uno/Any.hxx>

#include <map>
#include <vector>

namespace vcl
{
class PDFExtOutDevData;
}

namespace filter::ofd
{
/** Navigation data of a document: its outline and the link areas of its pages.

    The outline is a pre-order tree, the links are grouped by the page they
    belong to (exported page indices, the same numbering the package uses). */
struct Navigation
{
    std::vector<OutlineEntry> outlines;
    std::map<sal_Int32, std::vector<LinkAnnot>> links;

    bool empty() const { return outlines.empty() && links.empty(); }
};

/** Collects the outline and the link areas of a drawing or presentation
    document through the document's own UNO interfaces.

    The pages of such a document are addressable without a layout, so the
    renderer index of the pagination is the draw page index: rRendererPages maps
    a renderer index to the exported page index (-1 for a page that the export
    skipped).  Every exported page becomes one top level outline entry that is
    titled with the page name, and every shape hyperlink (Shape::Hyperlink)
    becomes a link area of the page the shape is drawn on.

    rSelection is the selection the export renders.  When it names shapes, the
    export writes those shapes alone as the first page of the package and not a
    page of the document: only their hyperlinks are collected there, in the
    coordinates of the page that carries them, which are the coordinates the
    module draws them with.  The slide list and the internal links of the
    document are not part of such an output, because the package has no page of
    the document to jump to.

    Documents of other modules (Writer, Calc) need their layout to know where a
    heading or a link ends up, which the pagination of this filter does not
    expose; they yield no navigation data here and get it from the recording of
    their pages instead, see appendPdfExportNavigation(). */
SAL_DLLPUBLIC Navigation collectNavigation(
    const css::uno::Reference<css::lang::XComponent>& rDocument, const css::uno::Any& rSelection,
    const std::vector<sal_Int32>& rRendererPages);

/** Appends the outline and the link areas that a module recorded for the PDF
    export of its pages.

    A module that only knows where a heading, a bookmark or a hyperlink ends up
    while it lays the page out hands that data to the output device of the
    render: Writer through SwEnhancedPDFExportHelper (outline, bookmarks, text
    and frame hyperlinks), every module with an EditEngine through the URL
    fields the drawinglayer records.  The data is read from the recording, so a
    module that records nothing adds nothing.

    The recorded page numbers are the pages of the module's own pagination, and
    rRecordedPages maps a recorded page number to the page of the package (-1 for
    a page the export skipped).  A module records the pages in the order of the
    page set of the output: SwEnhancedPDFExportHelper numbers a text document the
    way the PageRange enumeration of the export does, and a presentation records
    the page it is drawing, which is the renderer index because the export renders
    the whole pagination of a presentation.  An entry whose page or destination is
    not part of the package is added without a target, and a link without a target
    is dropped.

    bTakeOutline decides whether the recorded outline becomes the outline of the
    package.  Only the heading tree of a text document is one: a presentation
    records its slide list and a spreadsheet its sheet list, which are the pages
    of the package itself and which the export writes (or has never written)
    from the page data, so they are not taken from the recording.

    A link that the document already provides through its own interfaces (the
    shape hyperlinks of a presentation) is not added a second time: the geometry
    is compared with a small tolerance, because the two sources round
    differently, and the larger of two areas that contain each other is kept, so
    that the part of a page that a reader makes clickable does not shrink. */
SAL_DLLPUBLIC void appendPdfExportNavigation(const vcl::PDFExtOutDevData& rData,
                                             const std::vector<sal_Int32>& rRecordedPages,
                                             Navigation& rNavigation, bool bTakeOutline);
}
