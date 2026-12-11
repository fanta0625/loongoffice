/* This file is part of the LibreOffice project.
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/. */

#include "ofdnavigation.hxx"

#include <com/sun/star/awt/Point.hpp>
#include <com/sun/star/awt/Size.hpp>
#include <com/sun/star/beans/XPropertySet.hpp>
#include <com/sun/star/container/XIndexAccess.hpp>
#include <com/sun/star/drawing/XDrawPage.hpp>
#include <com/sun/star/drawing/XDrawPagesSupplier.hpp>
#include <com/sun/star/drawing/XShape.hpp>
#include <com/sun/star/drawing/XShapes.hpp>
#include <com/sun/star/lang/XServiceInfo.hpp>

#include <sal/log.hxx>
#include <vcl/outdev.hxx>
#include <vcl/pdfextoutdevdata.hxx>

#include <algorithm>
#include <cmath>
#include <map>
#include <vector>

using namespace css;

namespace filter::ofd
{
namespace
{
/// Documents describe their geometry in 1/100 mm, the OFD package in millimetres.
constexpr double constMMPerUnit = 0.01;

/// Rotation and shear are recorded in 1/100 degree.
constexpr double constDegreePerUnit = 0.01;

constexpr double constPi = 3.14159265358979323846;

/// One axis aligned area in page millimetres.
struct Rect
{
    double x = 0.0;
    double y = 0.0;
    double width = 0.0;
    double height = 0.0;
};

/** Reads a property that may not exist.

    A shape of a module without the property family (say a presentation shape
    without rotation) must not break the collection, so an unknown property is
    the same as an unset one. */
bool readProperty(const uno::Reference<beans::XPropertySet>& rProperties, const OUString& rName,
                  uno::Any& rValue)
{
    if (!rProperties.is())
        return false;
    try
    {
        rValue = rProperties->getPropertyValue(rName);
        return rValue.hasValue();
    }
    catch (const uno::Exception&)
    {
        return false;
    }
}

OUString readString(const uno::Reference<beans::XPropertySet>& rProperties, const OUString& rName)
{
    uno::Any aValue;
    OUString aText;
    if (readProperty(rProperties, rName, aValue))
        aValue >>= aText;
    return aText;
}

double readNumber(const uno::Reference<beans::XPropertySet>& rProperties, const OUString& rName)
{
    uno::Any aValue;
    double nValue = 0.0;
    if (!readProperty(rProperties, rName, aValue))
        return 0.0;
    if (!(aValue >>= nValue))
    {
        sal_Int32 nInt = 0;
        if (aValue >>= nInt)
            nValue = nInt;
    }
    return nValue;
}

/** The area a shape occupies on its page.

    The position and size of a shape describe its untransformed rectangle; a
    rotation or a shear is applied about the centre of that rectangle.  A reader
    makes the axis aligned bounding box of the transformed shape clickable, so
    the four corners are transformed and their bounding box is returned.  A
    mirrored shape keeps its rectangle (the mirror flips the content inside the
    box), which is why no separate mirroring step is needed. */
Rect shapeBounds(const uno::Reference<drawing::XShape>& rShape,
                 const uno::Reference<beans::XPropertySet>& rProperties)
{
    const awt::Point aPosition = rShape->getPosition();
    const awt::Size aSize = rShape->getSize();
    Rect aRect;
    aRect.width = std::max(0.0, aSize.Width * constMMPerUnit);
    aRect.height = std::max(0.0, aSize.Height * constMMPerUnit);
    aRect.x = aPosition.X * constMMPerUnit;
    aRect.y = aPosition.Y * constMMPerUnit;

    const double nRotation = readNumber(rProperties, u"RotateAngle"_ustr) * constDegreePerUnit;
    const double nShear = readNumber(rProperties, u"ShearAngle"_ustr) * constDegreePerUnit;
    if (nRotation == 0.0 && nShear == 0.0)
        return aRect;

    const double nCenterX = aRect.x + aRect.width / 2.0;
    const double nCenterY = aRect.y + aRect.height / 2.0;
    const double nHalfWidth = aRect.width / 2.0;
    const double nHalfHeight = aRect.height / 2.0;
    const double nShearFactor = std::tan(nShear * constPi / 180.0);
    const double nCos = std::cos(nRotation * constPi / 180.0);
    const double nSin = std::sin(nRotation * constPi / 180.0);

    double nMinX = 0.0;
    double nMinY = 0.0;
    double nMaxX = 0.0;
    double nMaxY = 0.0;
    bool bFirst = true;
    for (int nCorner = 0; nCorner < 4; ++nCorner)
    {
        const double nLocalX = (nCorner & 1) ? nHalfWidth : -nHalfWidth;
        const double nLocalY = (nCorner & 2) ? nHalfHeight : -nHalfHeight;
        // Shear moves a point sideways by its distance from the horizontal axis.
        const double nShearedX = nLocalX + nLocalY * nShearFactor;
        const double nX = nShearedX * nCos - nLocalY * nSin;
        const double nY = nShearedX * nSin + nLocalY * nCos;
        if (bFirst)
        {
            nMinX = nMaxX = nX;
            nMinY = nMaxY = nY;
            bFirst = false;
        }
        else
        {
            nMinX = std::min(nMinX, nX);
            nMaxX = std::max(nMaxX, nX);
            nMinY = std::min(nMinY, nY);
            nMaxY = std::max(nMaxY, nY);
        }
    }
    aRect.x = nCenterX + nMinX;
    aRect.y = nCenterY + nMinY;
    aRect.width = nMaxX - nMinX;
    aRect.height = nMaxY - nMinY;
    return aRect;
}

/** Adds the hyperlink of one shape to rLinks, if it has one.

    A link whose target cannot be resolved (an internal link to a name that is
    not a page of the export) is left out instead of writing a target that leads
    nowhere. */
void addShapeLink(const uno::Reference<drawing::XShape>& rShape,
                  const uno::Reference<beans::XPropertySet>& rProperties,
                  const std::map<OUString, sal_Int32>& rPageTargets,
                  std::vector<LinkAnnot>& rLinks)
{
    // The hyperlink of a drawing shape is its "Hyperlink" property (the UNO
    // name of com.sun.star.drawing.Shape::Hyperlink); a text range carries
    // "HyperLinkURL" instead, which is not a shape property.
    const OUString aUrl = readString(rProperties, u"Hyperlink"_ustr).trim();
    if (aUrl.isEmpty())
        return;

    const Rect aBounds = shapeBounds(rShape, rProperties);
    LinkAnnot aLink;
    aLink.placement.set(aBounds.x, aBounds.y, aBounds.x + aBounds.width,
                        aBounds.y + aBounds.height);
    if (aUrl.startsWith("#"))
    {
        // An internal link names a page by its name, like the PDF export of a
        // presentation resolves "#name" through the page names.
        const OUString aTarget = aUrl.copy(1);
        const auto it = rPageTargets.find(aTarget);
        if (it == rPageTargets.end())
        {
            SAL_INFO("filter.ofd", "OFD export dropped an internal link to unknown page \""
                                       << aTarget << "\"");
            return;
        }
        aLink.kind = LinkKind::Page;
        aLink.page = it->second;
    }
    else
    {
        aLink.kind = LinkKind::Uri;
        aLink.uri = aUrl;
    }
    // HyperLinkTarget (the frame a link opens in) has no OFD equivalent: a
    // reader opens a URI with its own viewer.
    rLinks.push_back(std::move(aLink));
}

/** Collects the hyperlinks of one shape into rLinks.

    A group shape can carry a hyperlink of its own, which makes its whole area
    clickable, and its children can carry their own links, so the group's link
    and the links of every descendant are collected. */
void collectShapeLinks(const uno::Reference<drawing::XShape>& rShape,
                       const std::map<OUString, sal_Int32>& rPageTargets,
                       std::vector<LinkAnnot>& rLinks)
{
    const uno::Reference<beans::XPropertySet> xProperties(rShape, uno::UNO_QUERY);
    addShapeLink(rShape, xProperties, rPageTargets, rLinks);

    const uno::Reference<drawing::XShapes> xGroup(rShape, uno::UNO_QUERY);
    const bool bGroup = xGroup.is()
                        && rShape->getShapeType() == u"com.sun.star.drawing.GroupShape"_ustr;
    if (!bGroup)
        return;
    const sal_Int32 nChildren = xGroup->getCount();
    for (sal_Int32 i = 0; i < nChildren; ++i)
    {
        const uno::Reference<drawing::XShape> xChild(xGroup->getByIndex(i), uno::UNO_QUERY);
        if (xChild.is())
            collectShapeLinks(xChild, rPageTargets, rLinks);
    }
}

/** Name of a draw page.

    sd exposes the page name as the read only LinkDisplayName of the page, which
    is the slide name of the Impress user interface; a page that carries a Name
    property is taken from there. */
OUString readPageName(const uno::Reference<drawing::XDrawPage>& rPage)
{
    const uno::Reference<beans::XPropertySet> xProperties(rPage, uno::UNO_QUERY);
    OUString aName = readString(xProperties, u"LinkDisplayName"_ustr).trim();
    if (aName.isEmpty())
        aName = readString(xProperties, u"Name"_ustr).trim();
    return aName;
}
}

Navigation collectNavigation(const uno::Reference<lang::XComponent>& rDocument,
                             const uno::Any& rSelection,
                             const std::vector<sal_Int32>& rRendererPages)
{
    Navigation aNavigation;
    const uno::Reference<lang::XServiceInfo> xInfo(rDocument, uno::UNO_QUERY);
    // A spreadsheet also supplies draw pages (one per sheet, for its form
    // controls), so only the document services that page a draw page per output
    // page are collected here.
    if (!xInfo.is()
        || !(xInfo->supportsService(u"com.sun.star.presentation.PresentationDocument"_ustr)
             || xInfo->supportsService(u"com.sun.star.drawing.DrawingDocument"_ustr)))
        return aNavigation;

    // The export of a selection of shapes writes those shapes alone as the first
    // page of the package.  They keep the coordinates of the page that carries
    // them (the module draws marked objects at their page position), but the
    // package has no page of the document, so only their external links have a
    // target: the page list and the internal links of the document are not part
    // of this output.  An empty selection is the document itself.
    uno::Reference<drawing::XShapes> xSelectedShapes;
    rSelection >>= xSelectedShapes;
    if (xSelectedShapes.is() && xSelectedShapes->getCount() > 0)
    {
        // The export rendered the selection as one page of the package, and that
        // page is the one the links belong to.
        const sal_Int32 nPage = rRendererPages.empty() ? -1 : rRendererPages.front();
        std::vector<LinkAnnot> aLinks;
        const std::map<OUString, sal_Int32> aPageTargets;
        const sal_Int32 nShapes = xSelectedShapes->getCount();
        for (sal_Int32 nShape = 0; nShape < nShapes; ++nShape)
        {
            const uno::Reference<drawing::XShape> xShape(xSelectedShapes->getByIndex(nShape),
                                                        uno::UNO_QUERY);
            if (xShape.is())
                collectShapeLinks(xShape, aPageTargets, aLinks);
        }
        if (nPage >= 0 && !aLinks.empty())
            aNavigation.links.emplace(nPage, std::move(aLinks));
        return aNavigation;
    }

    const uno::Reference<drawing::XDrawPagesSupplier> xSupplier(rDocument, uno::UNO_QUERY);
    if (!xSupplier.is())
        return aNavigation;
    uno::Reference<container::XIndexAccess> xPages;
    try
    {
        xPages.set(xSupplier->getDrawPages(), uno::UNO_QUERY);
    }
    catch (const uno::Exception& rError)
    {
        SAL_WARN("filter.ofd", "Unable to read the draw pages: " << rError.Message);
        return aNavigation;
    }
    if (!xPages.is())
        return aNavigation;

    const sal_Int32 nPages = std::min(xPages->getCount(), sal_Int32(rRendererPages.size()));
    std::vector<uno::Reference<drawing::XDrawPage>> aPageList(nPages);
    std::vector<OUString> aPageNames(nPages);
    std::map<OUString, sal_Int32> aPageTargets;
    for (sal_Int32 i = 0; i < nPages; ++i)
    {
        try
        {
            const uno::Reference<drawing::XDrawPage> xPage(xPages->getByIndex(i), uno::UNO_QUERY);
            if (!xPage.is())
                continue;
            aPageList[i] = xPage;
            aPageNames[i] = readPageName(xPage);
            const sal_Int32 nExported = rRendererPages[i];
            if (nExported < 0 || aPageNames[i].isEmpty())
                continue;
            // Every exported page is one top level entry: the outline of a
            // presentation is its slide list.
            aNavigation.outlines.push_back({ aPageNames[i], 0, nExported });
            aPageTargets.emplace(aPageNames[i], nExported);
        }
        catch (const uno::Exception& rError)
        {
            SAL_WARN("filter.ofd", "Unable to read page " << i << ": " << rError.Message);
        }
    }

    for (sal_Int32 i = 0; i < nPages; ++i)
    {
        const sal_Int32 nExported = rRendererPages[i];
        if (nExported < 0 || !aPageList[i].is())
            continue;
        std::vector<LinkAnnot> aLinks;
        try
        {
            const uno::Reference<container::XIndexAccess> xShapes(aPageList[i], uno::UNO_QUERY);
            const sal_Int32 nShapes = xShapes.is() ? xShapes->getCount() : 0;
            for (sal_Int32 nShape = 0; nShape < nShapes; ++nShape)
            {
                const uno::Reference<drawing::XShape> xShape(xShapes->getByIndex(nShape),
                                                            uno::UNO_QUERY);
                if (xShape.is())
                    collectShapeLinks(xShape, aPageTargets, aLinks);
            }
        }
        catch (const uno::Exception& rError)
        {
            SAL_WARN("filter.ofd", "Unable to read the shapes of page " << i << ": "
                                                                      << rError.Message);
        }
        if (!aLinks.empty())
            aNavigation.links.emplace(nExported, std::move(aLinks));
    }
    return aNavigation;
}

namespace
{
/** The page of the package for a page number of a recording.

    A recording numbers the pages in the order of the page set of the output: a
    module that paginates the whole document numbers them like its renderers,
    and a page range of the export renumbers them with the positions of the
    pages it selects.  The export therefore hands the mapping over, and a page it
    skipped yields -1, like a number without an entry. */
sal_Int32 exportedPage(sal_Int32 nRecordedPage, const std::vector<sal_Int32>& rRecordedPages)
{
    if (nRecordedPage < 0 || size_t(nRecordedPage) >= rRecordedPages.size())
        return -1;
    return rRecordedPages[size_t(nRecordedPage)];
}

/** The area of a recorded rectangle, in page millimetres.

    The recording keeps the MapMode of the moment the area was created.  It
    carries the unit and the origin of the page (Writer moves the origin to the
    top left corner of the page before it records a link or a destination), so a
    conversion with that MapMode yields page relative coordinates in the same
    direction OFD uses: X to the right, Y down.  A conversion to 1/100 mm keeps
    two decimals of a millimetre, which is finer than the recorded geometry. */
Placement toPageMM(const tools::Rectangle& rRect, const MapMode& rMapMode)
{
    const tools::Rectangle aRect
        = OutputDevice::LogicToLogic(rRect, rMapMode, MapMode(MapUnit::Map100thMM));
    Placement aPlacement;
    const double nLeft = std::min(aRect.Left(), aRect.Right()) / 100.0;
    const double nTop = std::min(aRect.Top(), aRect.Bottom()) / 100.0;
    const double nRight = std::max(aRect.Left(), aRect.Right()) / 100.0;
    const double nBottom = std::max(aRect.Top(), aRect.Bottom()) / 100.0;
    aPlacement.set(nLeft, nTop, nRight, nBottom);
    return aPlacement;
}

bool sameTarget(const LinkAnnot& rFirst, const LinkAnnot& rSecond)
{
    if (rFirst.kind != rSecond.kind)
        return false;
    return rFirst.kind == LinkKind::Uri ? rFirst.uri == rSecond.uri : rFirst.page == rSecond.page;
}

/// Tolerance of two areas that describe the same part of a page, in millimetres.
constexpr double constAreaTolerance = 0.1;

bool sameArea(const Placement& rFirst, const Placement& rSecond)
{
    return std::abs(rFirst.x - rSecond.x) <= constAreaTolerance
           && std::abs(rFirst.y - rSecond.y) <= constAreaTolerance
           && std::abs(rFirst.width - rSecond.width) <= constAreaTolerance
           && std::abs(rFirst.height - rSecond.height) <= constAreaTolerance;
}

/** Whether one area is part of the other one.

    Two sources describe the same clickable part of a page differently: the
    hyperlink of a presentation shape is its axis aligned bounding box (rotation
    and shear applied), while the click interaction of the same shape is its
    untransformed rectangle.  Both make the same part of the page clickable, so
    only one of them is written, and it is the larger one: the smaller area is
    part of the larger one, so the larger one makes exactly the same part of the
    page clickable. */
bool containsArea(const Placement& rOuter, const Placement& rInner)
{
    return rOuter.x <= rInner.x + constAreaTolerance
           && rOuter.y <= rInner.y + constAreaTolerance
           && rOuter.x + rOuter.width + constAreaTolerance >= rInner.x + rInner.width
           && rOuter.y + rOuter.height + constAreaTolerance >= rInner.y + rInner.height;
}

/** Adds a link area unless the page already carries the same one.

    Two areas with the same target that contain each other describe the same
    clickable part of the page, and the larger one is kept: dropping it in favour
    of the smaller one would make the rest of the larger one unclickable. */
void addLink(std::map<sal_Int32, std::vector<LinkAnnot>>& rLinks, sal_Int32 nPage,
             LinkAnnot aLink)
{
    auto& rPageLinks = rLinks[nPage];
    for (auto it = rPageLinks.begin(); it != rPageLinks.end(); ++it)
    {
        if (!sameTarget(*it, aLink))
            continue;
        if (sameArea(it->placement, aLink.placement)
            || containsArea(it->placement, aLink.placement))
            return;
        if (containsArea(aLink.placement, it->placement))
        {
            *it = std::move(aLink);
            return;
        }
    }
    rPageLinks.push_back(std::move(aLink));
}
}

void appendPdfExportNavigation(const vcl::PDFExtOutDevData& rData,
                               const std::vector<sal_Int32>& rRecordedPages,
                               Navigation& rNavigation, bool bTakeOutline)
{
    const vcl::CollectedNavigation aCollected = rData.GetCollectedNavigation();

    // Destination id to the page of the package; a destination on a page the
    // export did not write stays unknown, so an entry that points at it keeps no
    // target instead of pointing at another page.
    std::map<sal_Int32, sal_Int32> aDestPages;
    for (const auto& rDest : aCollected.dests)
        aDestPages.emplace(rDest.id, exportedPage(rDest.page, rRecordedPages));

    // Outline: the recording is the pre-order tree of the document, every item
    // naming its parent, so the depth of an item follows from its parent.  Only
    // a heading tree is an outline; a slide or sheet list is the page list of
    // the package itself and stays out of it.
    //
    // A title of blanks cannot be written (the standard requires the Title
    // attribute), and dropping such an item must not drop its children out of
    // the tree either: a skipped item is transparent, its children keep its own
    // place, so they stay below the nearest visible ancestor.
    std::map<sal_Int32, int> aChildDepth;
    if (bTakeOutline && rNavigation.outlines.empty())
    {
        for (const auto& rItem : aCollected.outlines)
        {
            int nDepth = 0;
            if (rItem.parent >= 0)
            {
                const auto it = aChildDepth.find(rItem.parent);
                if (it != aChildDepth.end())
                    nDepth = it->second;
            }
            const OUString aTitle = rItem.title.trim();
            if (aTitle.isEmpty())
            {
                aChildDepth.emplace(rItem.id, nDepth);
                continue;
            }
            aChildDepth.emplace(rItem.id, nDepth + 1);
            sal_Int32 nPage = -1;
            const auto itDest = aDestPages.find(rItem.destId);
            if (itDest != aDestPages.end())
                nPage = itDest->second;
            rNavigation.outlines.push_back({ aTitle, nDepth, nPage });
        }
    }

    // Links: an external address is written as it is, a link into the document
    // becomes a jump to the page of its destination.  A link carries one of the
    // two: the recording keeps the target that was set last on it (see
    // PDFExtOutDevData::GetCollectedNavigation()), and a destination wins over an
    // address that is still set, which is how PDFWriterImpl plays the two actions
    // in.
    for (const auto& rLink : aCollected.links)
    {
        const sal_Int32 nPage = exportedPage(rLink.page, rRecordedPages);
        if (nPage < 0)
            continue;
        LinkAnnot aLink;
        aLink.placement = toPageMM(rLink.rect, rLink.mapMode);
        if (aLink.placement.width <= 0.0 || aLink.placement.height <= 0.0)
            continue;
        if (rLink.destId >= 0)
        {
            const auto itDest = aDestPages.find(rLink.destId);
            if (itDest == aDestPages.end() || itDest->second < 0)
                continue;
            aLink.kind = LinkKind::Page;
            aLink.page = itDest->second;
        }
        else if (!rLink.url.isEmpty())
        {
            aLink.kind = LinkKind::Uri;
            aLink.uri = rLink.url;
        }
        else
            continue;
        addLink(rNavigation.links, nPage, std::move(aLink));
    }
}
}
