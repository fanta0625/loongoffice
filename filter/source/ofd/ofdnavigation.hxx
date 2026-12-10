/* This file is part of the LibreOffice project.
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/. */

#pragma once

#include <filter/ofd/OfdPackage.hxx>

#include <sal/saldllapi.h>
#include <sal/types.h>

#include <com/sun/star/lang/XComponent.hpp>

#include <map>
#include <vector>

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
    titled with the page name, and every shape hyperlink (HyperLinkURL) becomes a
    link area of the page the shape is drawn on.

    Documents of other modules (Writer, Calc) need their layout to know where a
    heading or a link ends up, which the pagination of this filter does not
    expose; they yield no navigation data. */
SAL_DLLPUBLIC Navigation collectNavigation(const css::uno::Reference<css::lang::XComponent>& rDocument,
                                           const std::vector<sal_Int32>& rRendererPages);
}
