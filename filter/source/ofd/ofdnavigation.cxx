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

/** Collects the hyperlinks of one shape into rLinks.

    A group shape carries no hyperlink of its own; its children do, so the
    collection descends into the group.  A link whose target cannot be resolved
    (an internal link to a name that is not a page of the export) is left out
    instead of writing a target that leads nowhere. */
void collectShapeLinks(const uno::Reference<drawing::XShape>& rShape,
                       const std::map<OUString, sal_Int32>& rPageTargets,
                       std::vector<LinkAnnot>& rLinks)
{
    const uno::Reference<drawing::XShapes> xGroup(rShape, uno::UNO_QUERY);
    const bool bGroup = xGroup.is()
                        && rShape->getShapeType() == u"com.sun.star.drawing.GroupShape"_ustr;
    if (bGroup)
    {
        const sal_Int32 nChildren = xGroup->getCount();
        for (sal_Int32 i = 0; i < nChildren; ++i)
        {
            const uno::Reference<drawing::XShape> xChild(xGroup->getByIndex(i), uno::UNO_QUERY);
            if (xChild.is())
                collectShapeLinks(xChild, rPageTargets, rLinks);
        }
        return;
    }

    const uno::Reference<beans::XPropertySet> xProperties(rShape, uno::UNO_QUERY);
    // The hyperlink of a drawing shape is its "Hyperlink" property (the UNO
    // name of com.sun.star.drawing.Shape::Hyperlink); a text range carries
    // "HyperLinkURL" instead, which is not a shape property.
    const OUString aUrl = readString(xProperties, u"Hyperlink"_ustr).trim();
    if (aUrl.isEmpty())
        return;

    const Rect aBounds = shapeBounds(rShape, xProperties);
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
    rLinks.push_back(aLink);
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
}
