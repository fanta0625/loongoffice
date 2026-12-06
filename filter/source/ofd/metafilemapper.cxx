/* This file is part of the LibreOffice project.
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/. */

#include "metafilemapper.hxx"

#include <filter/ofd/OfdPackage.hxx>

#include <basegfx/matrix/b2dhommatrix.hxx>
#include <basegfx/matrix/b2dhommatrixtools.hxx>
#include <basegfx/polygon/b2dpolygon.hxx>
#include <basegfx/polygon/b2dpolygontools.hxx>
#include <basegfx/polygon/b2dpolypolygon.hxx>
#include <basegfx/polygon/b2dpolypolygontools.hxx>
#include <basegfx/range/b2drange.hxx>
#include <rtl/math.hxx>
#include <sal/log.hxx>
#include <tools/fract.hxx>
#include <tools/poly.hxx>
#include <tools/stream.hxx>
#include <vcl/bitmap.hxx>
#include <vcl/alpha.hxx>
#include <vcl/gdimtf.hxx>
#include <vcl/gradient.hxx>
#include <vcl/metaact.hxx>
#include <vcl/outdev.hxx>
#include <vcl/filter/PngImageWriter.hxx>
#include <vcl/region.hxx>
#include <vcl/svapp.hxx>
#include <vcl/virdev.hxx>
#include <vcl/graph.hxx>
#include <vcl/metric.hxx>
#include <vcl/wall.hxx>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace filter::ofd
{
namespace
{
constexpr double constMMPerLogical = 0.01;
constexpr double constRasterDPI = 300.0;

Point roundedPoint(const basegfx::B2DPoint& rPoint)
{
    return Point(basegfx::fround<tools::Long>(rPoint.getX()),
                 basegfx::fround<tools::Long>(rPoint.getY()));
}

basegfx::B2DPoint toMM(const Point& rPoint, const MapMode& rMapMode)
{
    const Point aPoint = OutputDevice::LogicToLogic(rPoint, rMapMode, MapMode(MapUnit::Map100thMM));
    return basegfx::B2DPoint(aPoint.X() * constMMPerLogical, aPoint.Y() * constMMPerLogical);
}

double toMM(tools::Long nValue, const MapMode& rMapMode, bool bVertical)
{
    const Size aSize = OutputDevice::LogicToLogic(
        bVertical ? Size(0, nValue) : Size(nValue, 0), rMapMode, MapMode(MapUnit::Map100thMM));
    return (bVertical ? aSize.Height() : aSize.Width()) * constMMPerLogical;
}

basegfx::B2DRange toMM(const tools::Rectangle& rRect, const MapMode& rMapMode)
{
    const basegfx::B2DPoint aFirst = toMM(rRect.TopLeft(), rMapMode);
    const basegfx::B2DPoint aSecond
        = toMM(Point(rRect.Right() + 1, rRect.Bottom() + 1), rMapMode);
    return basegfx::B2DRange(std::min(aFirst.getX(), aSecond.getX()),
                             std::min(aFirst.getY(), aSecond.getY()),
                             std::max(aFirst.getX(), aSecond.getX()),
                             std::max(aFirst.getY(), aSecond.getY()));
}

basegfx::B2DPolygon toMM(const tools::Polygon& rPolygon, const MapMode& rMapMode)
{
    const basegfx::B2DPolygon aSource(rPolygon.getB2DPolygon());
    basegfx::B2DPolygon aResult;
    const sal_uInt32 nCount = aSource.count();
    aResult.reserve(nCount);
    for (sal_uInt32 i = 0; i < nCount; ++i)
        aResult.append(toMM(roundedPoint(aSource.getB2DPoint(i)), rMapMode));
    if (aSource.areControlPointsUsed())
    {
        for (sal_uInt32 i = 0; i < nCount; ++i)
        {
            const basegfx::B2DPoint aPoint = aSource.getB2DPoint(i);
            const basegfx::B2DPoint aNext = aSource.getNextControlPoint(i);
            if (aNext != aPoint)
                aResult.setNextControlPoint(i, toMM(roundedPoint(aNext), rMapMode));
            const basegfx::B2DPoint aPrevious = aSource.getPrevControlPoint(i);
            if (aPrevious != aPoint)
                aResult.setPrevControlPoint(i, toMM(roundedPoint(aPrevious), rMapMode));
        }
    }
    if (aSource.isClosed() && nCount > 2)
        aResult.setClosed(true);
    return aResult;
}

basegfx::B2DPolyPolygon toMM(const tools::PolyPolygon& rPolyPolygon, const MapMode& rMapMode)
{
    basegfx::B2DPolyPolygon aResult;
    for (sal_uInt16 i = 0; i < rPolyPolygon.Count(); ++i)
        aResult.append(toMM(rPolyPolygon[i], rMapMode));
    return aResult;
}

basegfx::B2DPolyPolygon toMM(const vcl::Region& rRegion, const MapMode& rMapMode)
{
    basegfx::B2DPolyPolygon aResult;
    const basegfx::B2DPolyPolygon aRegion = rRegion.GetAsB2DPolyPolygon();
    for (const auto& rPolygon : aRegion)
    {
        basegfx::B2DPolygon aConverted;
        for (sal_uInt32 i = 0; i < rPolygon.count(); ++i)
            aConverted.append(toMM(roundedPoint(rPolygon.getB2DPoint(i)), rMapMode));
        if (aConverted.count() > 2)
        {
            aConverted.setClosed(true);
            aResult.append(aConverted);
        }
    }
    return aResult;
}

std::vector<PathCommand> toCommands(const basegfx::B2DPolyPolygon& rPolyPolygon)
{
    std::vector<PathCommand> aCommands;
    const bool bCurves = rPolyPolygon.areControlPointsUsed();
    for (const auto& rPolygon : rPolyPolygon)
    {
        const sal_uInt32 nCount = rPolygon.count();
        if (nCount < 2)
            continue;
        PathCommand aMove;
        aMove.op = 'M';
        aMove.points[0] = rPolygon.getB2DPoint(0).getX();
        aMove.points[1] = rPolygon.getB2DPoint(0).getY();
        aCommands.push_back(aMove);
        const bool bClosed = rPolygon.isClosed();
        const sal_uInt32 nSegments = bClosed ? nCount : nCount - 1;
        for (sal_uInt32 i = 1; i <= nSegments; ++i)
        {
            const sal_uInt32 nIndex = i % nCount;
            const basegfx::B2DPoint aEnd = rPolygon.getB2DPoint(nIndex);
            if (bCurves && i < nCount && rPolygon.isNextControlPointUsed(i - 1))
            {
                const basegfx::B2DPoint aControl1 = rPolygon.getNextControlPoint(i - 1);
                const basegfx::B2DPoint aControl2 = rPolygon.getPrevControlPoint(nIndex);
                PathCommand aCurve;
                aCurve.op = 'B';
                aCurve.points[0] = aControl1.getX();
                aCurve.points[1] = aControl1.getY();
                aCurve.points[2] = aControl2.getX();
                aCurve.points[3] = aControl2.getY();
                aCurve.points[4] = aEnd.getX();
                aCurve.points[5] = aEnd.getY();
                aCommands.push_back(aCurve);
            }
            else
            {
                PathCommand aLine;
                aLine.op = 'L';
                aLine.points[0] = aEnd.getX();
                aLine.points[1] = aEnd.getY();
                aCommands.push_back(aLine);
            }
        }
        if (bClosed)
        {
            PathCommand aClose;
            aClose.op = 'C';
            aCommands.push_back(aClose);
        }
    }
    return aCommands;
}

bool isUsable(const basegfx::B2DRange& rRange)
{
    return rtl::math::isFinite(rRange.getMinX()) && rtl::math::isFinite(rRange.getMinY())
           && rtl::math::isFinite(rRange.getWidth()) && rtl::math::isFinite(rRange.getHeight())
           && rRange.getWidth() >= 0.0 && rRange.getHeight() >= 0.0;
}

Color toColor(const ::Color& rColor)
{
    Color aColor;
    if (rColor == COL_TRANSPARENT || rColor.GetAlpha() == 0)
        return aColor;
    aColor.visible = true;
    aColor.rgb.r = rColor.GetRed() / 255.0;
    aColor.rgb.g = rColor.GetGreen() / 255.0;
    aColor.rgb.b = rColor.GetBlue() / 255.0;
    aColor.alpha = rColor.GetAlpha() / 255.0;
    return aColor;
}

/// Rotation by nAngle; a local direction (1,0) maps to (cos, -sin) because the
/// page coordinate system has Y growing downwards.
basegfx::B2DHomMatrix rotationMatrix(double nAngle)
{
    const double nCos = std::cos(nAngle);
    const double nSin = std::sin(nAngle);
    basegfx::B2DHomMatrix aMatrix;
    aMatrix.set(0, 0, nCos);
    aMatrix.set(0, 1, nSin);
    aMatrix.set(1, 0, -nSin);
    aMatrix.set(1, 1, nCos);
    return aMatrix;
}

/** page = Boundary.topLeft + CTM * local */
basegfx::B2DHomMatrix localToPage(const Placement& rPlacement)
{
    const auto& rCtm = rPlacement.ctm;
    basegfx::B2DHomMatrix aMatrix;
    aMatrix.set(0, 0, rCtm[0]);
    aMatrix.set(1, 0, rCtm[1]);
    aMatrix.set(0, 1, rCtm[2]);
    aMatrix.set(1, 1, rCtm[3]);
    aMatrix.set(0, 2, rPlacement.x);
    aMatrix.set(1, 2, rPlacement.y);
    return aMatrix;
}

struct MapperState
{
    MapMode mapMode;
    ::Color lineColor = COL_TRANSPARENT;
    ::Color fillColor = COL_TRANSPARENT;
    ::Color textColor = COL_BLACK;
    vcl::Font font;
    double alpha = 1.0;
    /// Clip areas in page millimetres; every entry further restricts the area.
    std::vector<basegfx::B2DPolyPolygon> clip;
};

struct Statistics
{
    std::map<int, sal_Int32> actions;
    std::map<OUString, sal_Int32> degraded;
};
}

struct MetaFileMapper::Impl
{
    Package& package;
    sal_Int32 pageIndex;
    double pageWidth;
    double pageHeight;
    sal_Int32 mapped = 0;
    sal_Int32 skipped = 0;
    std::vector<MapperState> stateStack;
    Statistics statistics;

    Impl(Package& rPackage, sal_Int32 nPageIndex, double nWidth, double nHeight)
        : package(rPackage)
        , pageIndex(nPageIndex)
        , pageWidth(nWidth)
        , pageHeight(nHeight)
    {
    }

    void degrade(const OUString& rKind, const OUString& rDetail)
    {
        // Report every degradation once per page and kind to keep the report
        // readable for documents with many similar objects.
        auto& rCount = statistics.degraded[rKind];
        if (rCount++ == 0)
            package.addWarning(pageIndex, rKind, rDetail);
    }

    basegfx::B2DRange pageRange() const { return basegfx::B2DRange(0.0, 0.0, pageWidth, pageHeight); }

    basegfx::B2DRange clipRange(const MapperState& rState) const
    {
        basegfx::B2DRange aRange = pageRange();
        for (const auto& rClip : rState.clip)
        {
            if (!rClip.count())
                continue;
            const basegfx::B2DRange aClipRange = rClip.getB2DRange();
            if (!isUsable(aClipRange))
                continue;
            aRange.intersect(aClipRange);
        }
        return aRange;
    }

    /// Page-space clip areas expressed in the local coordinates of an object.
    std::vector<ClipPath> localClips(const MapperState& rState, const Placement& rPlacement) const
    {
        if (rState.clip.empty())
            return {};
        const basegfx::B2DRange aObjectRange(rPlacement.x, rPlacement.y,
                                            rPlacement.x + rPlacement.width,
                                            rPlacement.y + rPlacement.height);
        basegfx::B2DHomMatrix aPageToLocal(localToPage(rPlacement));
        if (!aPageToLocal.invert())
            return {};
        std::vector<ClipPath> aClips;
        for (const auto& rClip : rState.clip)
        {
            if (!rClip.count())
                continue;
            const basegfx::B2DRange aPageRange = rClip.getB2DRange();
            // A clip that already covers the object adds nothing.
            if (!isUsable(aPageRange) || aPageRange.isInside(aObjectRange))
                continue;
            basegfx::B2DPolyPolygon aLocal(rClip);
            aLocal.transform(aPageToLocal);
            const basegfx::B2DRange aRange = aLocal.getB2DRange();
            if (!isUsable(aRange) || aRange.isEmpty())
                continue;
            ClipPath aClip;
            aClip.commands = toCommands(aLocal);
            if (!aClip.commands.empty())
                aClips.push_back(std::move(aClip));
        }
        return aClips;
    }

    static std::vector<sal_uInt8> toPng(const Bitmap& rBitmap)
    {
        if (rBitmap.IsEmpty())
            return {};
        SvMemoryStream aStream;
        vcl::PngImageWriter aWriter(aStream);
        if (!aWriter.write(Graphic(rBitmap)))
            return {};
        const sal_uInt8* pData = static_cast<const sal_uInt8*>(aStream.GetData());
        return std::vector<sal_uInt8>(pData, pData + aStream.Tell());
    }

    /** Rasterises a recorded sub-metafile into an image object.  Only used for
        operations that OFD cannot express as vector objects. */
    void rasterize(const GDIMetaFile& rMetaFile, basegfx::B2DRange aTarget,
                   const MapperState& rState, std::u16string_view rKind)
    {
        const basegfx::B2DRange aClip = clipRange(rState);
        if (isUsable(aClip) && !aClip.isEmpty())
            aTarget.intersect(aClip);
        if (!isUsable(aTarget) || aTarget.isEmpty() || aTarget.getWidth() < 0.02
            || aTarget.getHeight() < 0.02)
        {
            degrade(OUString(rKind), u"the affected area is empty"_ustr);
            return;
        }
        // Keep a single fallback bounded, so that an unexpected effect cannot
        // turn a whole page into a large bitmap.
        constexpr double constMaxPixels = 2048.0 * 2048.0;
        double nScale = constRasterDPI / 25.4 / 100.0;
        double nWidth = aTarget.getWidth() * 100.0 * nScale;
        double nHeight = aTarget.getHeight() * 100.0 * nScale;
        if (nWidth * nHeight > constMaxPixels)
        {
            const double nFactor = std::sqrt(constMaxPixels / (nWidth * nHeight));
            nScale *= nFactor;
            nWidth *= nFactor;
            nHeight *= nFactor;
        }
        const sal_Int32 nPixelsX = std::max<sal_Int32>(1, std::lround(nWidth));
        const sal_Int32 nPixelsY = std::max<sal_Int32>(1, std::lround(nHeight));

        ScopedVclPtrInstance<VirtualDevice> aDevice(DeviceFormat::WITH_ALPHA);
        const MapMode aMapMode(MapUnit::Map100thMM, Point(), Fraction(nScale), Fraction(nScale));
        aDevice->SetMapMode(aMapMode);
        aDevice->SetOutputSizePixel(Size(nPixelsX, nPixelsY));
        aDevice->SetBackground(Wallpaper(COL_TRANSPARENT));
        aDevice->Erase();
        const Size aTargetSize(tools::Long(std::lround(aTarget.getWidth() * 100.0)),
                               tools::Long(std::lround(aTarget.getHeight() * 100.0)));
        GDIMetaFile aPlay(rMetaFile);
        aPlay.Play(*aDevice, Point(0, 0), aTargetSize);

        const Bitmap aBitmap = aDevice->GetBitmap(Point(0, 0), Size(nPixelsX, nPixelsY));
        ImageObject aObject;
        aObject.data = toPng(aBitmap);
        if (aObject.data.empty())
        {
            degrade(OUString(rKind), u"rasterisation produced no image"_ustr);
            return;
        }
        aObject.placement.set(aTarget.getMinX(), aTarget.getMinY(), aTarget.getMaxX(),
                              aTarget.getMaxY());
        aObject.placement.ctm = { aObject.placement.width, 0.0, 0.0, aObject.placement.height, 0.0,
                                  0.0 };
        aObject.extension = u"png"_ustr;
        aObject.alpha = rState.alpha;
        package.addImage(aObject);
        ++mapped;
    }

    void addPath(const basegfx::B2DPolyPolygon& rGeometry, const MapperState& rState, bool bFill,
                 bool bStroke, double nLineWidth)
    {
        if (!rGeometry.count())
            return;
        if (bFill && rState.fillColor == COL_TRANSPARENT)
            bFill = false;
        if (bStroke && rState.lineColor == COL_TRANSPARENT)
            bStroke = false;
        if (!bFill && !bStroke)
        {
            ++skipped;
            return;
        }
        basegfx::B2DRange aRange = rGeometry.getB2DRange();
        if (!isUsable(aRange) || aRange.isEmpty())
            return;
        if (bStroke)
            aRange.grow(std::max(0.0, nLineWidth) / 2.0 + 0.05);

        PathObject aObject;
        aObject.placement.set(aRange.getMinX(), aRange.getMinY(), aRange.getMaxX(),
                              aRange.getMaxY());
        basegfx::B2DPolyPolygon aLocal(rGeometry);
        aLocal.transform(basegfx::utils::createTranslateB2DHomMatrix(-aObject.placement.x,
                                                                    -aObject.placement.y));
        aObject.commands = toCommands(aLocal);
        if (aObject.commands.empty())
            return;
        aObject.fill = bFill;
        aObject.stroke = bStroke;
        aObject.fillColor = toColor(rState.fillColor);
        aObject.strokeColor = toColor(rState.lineColor);
        aObject.lineWidth = bStroke ? nLineWidth : 0.0;
        aObject.alpha = rState.alpha;
        aObject.clips = localClips(rState, aObject.placement);
        package.addPath(aObject);
        ++mapped;
    }

    void addImage(Bitmap aBitmap, const basegfx::B2DRange& rTarget, const MapperState& rState)
    {
        if (aBitmap.IsEmpty() || !isUsable(rTarget) || rTarget.isEmpty())
            return;
        basegfx::B2DRange aTarget = rTarget;
        const basegfx::B2DRange aClip = clipRange(rState);
        if (isUsable(aClip) && !aClip.isEmpty() && !aClip.isInside(aTarget))
        {
            basegfx::B2DRange aVisible(rTarget);
            aVisible.intersect(aClip);
            if (!isUsable(aVisible) || aVisible.isEmpty())
            {
                ++skipped;
                return;
            }
            const Size aSize = aBitmap.GetSizePixel();
            if (aSize.Width() > 1 && aSize.Height() > 1 && rTarget.getWidth() > 0.0
                && rTarget.getHeight() > 0.0)
            {
                const double nLeft = (aVisible.getMinX() - rTarget.getMinX()) / rTarget.getWidth();
                const double nTop = (aVisible.getMinY() - rTarget.getMinY()) / rTarget.getHeight();
                const double nRight = (aVisible.getMaxX() - rTarget.getMinX()) / rTarget.getWidth();
                const double nBottom
                    = (aVisible.getMaxY() - rTarget.getMinY()) / rTarget.getHeight();
                tools::Rectangle aSource(
                    Point(tools::Long(std::floor(nLeft * aSize.Width())),
                          tools::Long(std::floor(nTop * aSize.Height()))),
                    Size(tools::Long(std::ceil((nRight - nLeft) * aSize.Width())),
                         tools::Long(std::ceil((nBottom - nTop) * aSize.Height()))));
                aSource.Intersection(tools::Rectangle(Point(0, 0), aSize));
                if (!aSource.IsEmpty())
                {
                    aBitmap.Crop(aSource);
                    aTarget = aVisible;
                }
            }
        }
        if (aTarget.getWidth() < 0.02 || aTarget.getHeight() < 0.02)
        {
            ++skipped;
            return;
        }
        ImageObject aObject;
        aObject.placement.set(aTarget.getMinX(), aTarget.getMinY(), aTarget.getMaxX(),
                              aTarget.getMaxY());
        // Readers map an image resource onto the unit square given by the CTM.
        aObject.placement.ctm = { aObject.placement.width, 0.0, 0.0, aObject.placement.height, 0.0,
                                  0.0 };
        aObject.data = toPng(aBitmap);
        aObject.extension = u"png"_ustr;
        aObject.alpha = rState.alpha;
        if (aObject.data.empty())
        {
            degrade(u"image"_ustr, u"PNG encoding failed"_ustr);
            return;
        }
        aObject.clips = localClips(rState, aObject.placement);
        package.addImage(aObject);
        ++mapped;
    }

    void addImageAt(const Bitmap& rBitmap, const Point& rPoint, const MapperState& rState)
    {
        const basegfx::B2DPoint aTopLeft = toMM(rPoint, rState.mapMode);
        const Size aSize = rBitmap.GetSizePixel();
        addImage(Bitmap(rBitmap),
                 basegfx::B2DRange(aTopLeft.getX(), aTopLeft.getY(),
                                   aTopLeft.getX() + toMM(aSize.Width(), rState.mapMode, false),
                                   aTopLeft.getY() + toMM(aSize.Height(), rState.mapMode, true)),
                 rState);
    }

    void addTextObject(const OUString& rText, const basegfx::B2DPoint& rBaseline,
                       const std::vector<double>& rAdvances, const MapperState& rState);
    void addGlyphOutlines(const OUString& rText, const basegfx::B2DPoint& rBaseline,
                          const MapperState& rState);
    void processActions(const GDIMetaFile& rMetaFile, MapperState& rState, int nDepth);
    void processAction(const MetaAction& rAction, MapperState& rState, int nDepth);
};

void MetaFileMapper::Impl::addGlyphOutlines(const OUString& rText,
                                            const basegfx::B2DPoint& rBaseline,
                                            const MapperState& rState)
{
    ScopedVclPtrInstance<VirtualDevice> aDevice;
    aDevice->SetMapMode(MapMode(MapUnit::Map100thMM));
    vcl::Font aFont(rState.font);
    aFont.SetAlignment(ALIGN_BASELINE);
    aDevice->SetFont(aFont);
    basegfx::B2DPolyPolygonVector aGlyphs;
    if (!aDevice->GetTextOutlines(aGlyphs, rText, 0))
    {
        degrade(u"text-outline"_ustr, u"glyph outlines are not available"_ustr);
        return;
    }
    basegfx::B2DPolyPolygon aGeometry;
    for (const auto& rGlyph : aGlyphs)
        aGeometry.append(rGlyph);
    if (!aGeometry.count())
        return;
    // Outlines are in device units (1/100 mm) around the baseline origin.
    basegfx::B2DHomMatrix aTransform;
    aTransform.set(0, 0, constMMPerLogical);
    aTransform.set(1, 1, constMMPerLogical);
    const double nOrientation = rState.font.GetOrientation().get() * 0.1 * M_PI / 180.0;
    if (std::abs(nOrientation) > 1e-9)
        aGeometry.transform(rotationMatrix(nOrientation));
    aGeometry.transform(aTransform);
    basegfx::B2DHomMatrix aTranslate
        = basegfx::utils::createTranslateB2DHomMatrix(rBaseline.getX(), rBaseline.getY());
    aGeometry.transform(aTranslate);

    MapperState aOutline(rState);
    // Outlined text is stroke only; a reader must show the same glyph contours
    // and counters instead of substituting a different font.
    aOutline.fillColor = COL_TRANSPARENT;
    aOutline.lineColor = rState.textColor;
    const double nSize = std::abs(rState.font.GetFontSize().Height()) * constMMPerLogical;
    addPath(aGeometry, aOutline, false, true, std::max(0.03, nSize * 0.005));
}

void MetaFileMapper::Impl::addTextObject(const OUString& rText,
                                         const basegfx::B2DPoint& rBaseline,
                                         const std::vector<double>& rAdvances,
                                         const MapperState& rState)
{
    if (rText.isEmpty())
        return;
    if (rState.font.IsOutline())
    {
        addGlyphOutlines(rText, rBaseline, rState);
        return;
    }
    const vcl::Font& rFont = rState.font;
    ScopedVclPtrInstance<VirtualDevice> aDevice;
    aDevice->SetMapMode(MapMode(MapUnit::Map100thMM));
    aDevice->SetFont(rFont);
    const FontMetric aMetric = aDevice->GetFontMetric();
    const double nAscent = std::abs(aMetric.GetAscent()) * constMMPerLogical;
    const double nDescent = std::abs(aMetric.GetDescent()) * constMMPerLogical;
    const double nSize = std::abs(rFont.GetFontSize().Height()) * constMMPerLogical;
    if (nSize <= 0.0)
        return;

    std::vector<double> aAdvances = rAdvances;
    if (aAdvances.size() != static_cast<size_t>(rText.getLength()))
    {
        KernArray aWidths;
        aDevice->GetTextArray(rText, &aWidths);
        aAdvances.assign(static_cast<size_t>(rText.getLength()), 0.0);
        for (sal_Int32 i = 0; i < rText.getLength(); ++i)
            if (i < static_cast<sal_Int32>(aWidths.size()))
                aAdvances[size_t(i)] = aWidths[i] * constMMPerLogical;
    }

    // OFD advances are per character, so surrogate pairs are merged.
    OUString aText;
    std::vector<double> aCharacterAdvances;
    double nTextWidth = 0.0;
    {
        const sal_Unicode* pData = rText.getStr();
        sal_Int32 i = 0;
        while (i < rText.getLength())
        {
            double nAdvance = aAdvances[size_t(i)];
            if (pData[i] >= 0xd800 && pData[i] <= 0xdbff && i + 1 < rText.getLength()
                && pData[i + 1] >= 0xdc00 && pData[i + 1] <= 0xdfff)
            {
                aText += rText.copy(i, 2);
                nAdvance += aAdvances[size_t(i) + 1];
                i += 2;
            }
            else
            {
                aText += rText.copy(i, 1);
                ++i;
            }
            aCharacterAdvances.push_back(nAdvance);
            nTextWidth += nAdvance;
        }
    }
    if (aText.isEmpty())
        return;

    const double nOrientation = rFont.GetOrientation().get() * 0.1 * M_PI / 180.0;
    const basegfx::B2DHomMatrix aRotation(rotationMatrix(nOrientation));

    const double nPad = std::max(0.25, std::max(nSize, 1.0) * 0.05);
    const double nLocalWidth = std::max(nTextWidth, 0.1) + 2.0 * nPad;
    const double nLocalHeight = nAscent + nDescent + 2.0 * nPad;
    const basegfx::B2DPoint aLocalBaseline(nPad, nPad + nAscent);

    // page = Boundary.topLeft + CTM * local.  Pick the local box, then place its
    // rotated axis aligned box on the page; the baseline stays the anchor of the
    // glyph positions.
    const basegfx::B2DPoint aCorners[4] = { basegfx::B2DPoint(0.0, 0.0),
                                            basegfx::B2DPoint(nLocalWidth, 0.0),
                                            basegfx::B2DPoint(nLocalWidth, nLocalHeight),
                                            basegfx::B2DPoint(0.0, nLocalHeight) };
    double nMinX = std::numeric_limits<double>::max();
    double nMinY = nMinX;
    double nMaxX = -nMinX;
    double nMaxY = -nMinX;
    for (const auto& rCorner : aCorners)
    {
        const basegfx::B2DPoint aMapped = aRotation * rCorner;
        nMinX = std::min(nMinX, aMapped.getX());
        nMinY = std::min(nMinY, aMapped.getY());
        nMaxX = std::max(nMaxX, aMapped.getX());
        nMaxY = std::max(nMaxY, aMapped.getY());
    }
    // Shift the local box so that the rotated box starts at the anchor; readers
    // that clip in local space and readers that clip in page space then both
    // keep the whole text.
    const double nShiftX = -nMinX;
    const double nShiftY = -nMinY;

    Placement aPlacement;
    const basegfx::B2DPoint aShiftedBaseline(aLocalBaseline.getX() + nShiftX,
                                             aLocalBaseline.getY() + nShiftY);
    const basegfx::B2DPoint aAnchor
        = rBaseline - (aRotation * aShiftedBaseline);
    aPlacement.x = aAnchor.getX();
    aPlacement.y = aAnchor.getY();
    aPlacement.width = nMaxX - nMinX;
    aPlacement.height = nMaxY - nMinY;
    if (std::abs(nOrientation) > 1e-9)
    {
        aPlacement.ctm = { aRotation.get(0, 0), aRotation.get(1, 0), aRotation.get(0, 1),
                           aRotation.get(1, 1), 0.0, 0.0 };
    }

    TextObject aObject;
    aObject.placement = aPlacement;
    TextCode aCode;
    aCode.text = aText;
    aCode.x = aShiftedBaseline.getX();
    aCode.y = aShiftedBaseline.getY();
    aCode.advances = aCharacterAdvances;
    aObject.run.codes.push_back(std::move(aCode));
    aObject.run.familyName = rFont.GetFamilyName();
    aObject.run.size = nSize;
    aObject.run.bold = rFont.GetWeight() >= WEIGHT_BOLD;
    aObject.run.italic = rFont.GetItalic() != ITALIC_NONE;
    aObject.fill = toColor(rState.textColor);
    if (!aObject.fill.visible)
        aObject.fill = toColor(COL_BLACK);
    aObject.alpha = rState.alpha;

    aObject.clips = localClips(rState, aPlacement);
    package.addText(aObject);
    ++mapped;
}

void MetaFileMapper::Impl::processAction(const MetaAction& rAction, MapperState& rState,
                                         int nDepth)
{
    statistics.actions[int(rAction.GetType())] += 1;
    switch (rAction.GetType())
    {
        case MetaActionType::MAPMODE:
            rState.mapMode = static_cast<const MetaMapModeAction&>(rAction).GetMapMode();
            return;
        case MetaActionType::PUSH:
            stateStack.push_back(rState);
            return;
        case MetaActionType::POP:
            if (!stateStack.empty())
            {
                rState = stateStack.back();
                stateStack.pop_back();
            }
            return;
        case MetaActionType::COMMENT:
        case MetaActionType::TEXTLINECOLOR:
        case MetaActionType::TEXTLINE:
        case MetaActionType::OVERLINECOLOR:
        case MetaActionType::TEXTFILLCOLOR:
        case MetaActionType::TEXTALIGN:
        case MetaActionType::LAYOUTMODE:
        case MetaActionType::TEXTLANGUAGE:
        case MetaActionType::REFPOINT:
        case MetaActionType::PIXEL:
        case MetaActionType::POINT:
            // No OFD counterpart: these only describe device state or hints.
            ++skipped;
            return;
        case MetaActionType::LINECOLOR:
            rState.lineColor = static_cast<const MetaLineColorAction&>(rAction).GetColor();
            return;
        case MetaActionType::FILLCOLOR:
            rState.fillColor = static_cast<const MetaFillColorAction&>(rAction).GetColor();
            return;
        case MetaActionType::TEXTCOLOR:
            rState.textColor = static_cast<const MetaTextColorAction&>(rAction).GetColor();
            return;
        case MetaActionType::FONT:
            rState.font = static_cast<const MetaFontAction&>(rAction).GetFont();
            return;
        case MetaActionType::CLIPREGION:
            rState.clip.clear();
            rState.clip.push_back(
                toMM(static_cast<const MetaClipRegionAction&>(rAction).GetRegion(), rState.mapMode));
            return;
        case MetaActionType::ISECTRECTCLIPREGION:
        {
            const basegfx::B2DRange aRange = toMM(
                static_cast<const MetaISectRectClipRegionAction&>(rAction).GetRect(),
                rState.mapMode);
            basegfx::B2DPolygon aPolygon;
            aPolygon.append(basegfx::B2DPoint(aRange.getMinX(), aRange.getMinY()));
            aPolygon.append(basegfx::B2DPoint(aRange.getMaxX(), aRange.getMinY()));
            aPolygon.append(basegfx::B2DPoint(aRange.getMaxX(), aRange.getMaxY()));
            aPolygon.append(basegfx::B2DPoint(aRange.getMinX(), aRange.getMaxY()));
            aPolygon.setClosed(true);
            basegfx::B2DPolyPolygon aClip;
            aClip.append(aPolygon);
            rState.clip.push_back(std::move(aClip));
            return;
        }
        case MetaActionType::ISECTREGIONCLIPREGION:
            rState.clip.push_back(
                toMM(static_cast<const MetaISectRegionClipRegionAction&>(rAction).GetRegion(),
                     rState.mapMode));
            return;
        case MetaActionType::MOVECLIPREGION:
        {
            const auto& rMove = static_cast<const MetaMoveClipRegionAction&>(rAction);
            if (!rState.clip.empty())
            {
                basegfx::B2DPolyPolygon aMoved(rState.clip.back());
                aMoved.transform(basegfx::utils::createTranslateB2DHomMatrix(
                    toMM(rMove.GetHorzMove(), rState.mapMode, false),
                    toMM(rMove.GetVertMove(), rState.mapMode, true)));
                rState.clip.back() = std::move(aMoved);
            }
            return;
        }
        case MetaActionType::POLYLINE:
        {
            const auto& rPolyLine = static_cast<const MetaPolyLineAction&>(rAction);
            basegfx::B2DPolyPolygon aGeometry;
            aGeometry.append(toMM(rPolyLine.GetPolygon(), rState.mapMode));
            addPath(aGeometry, rState, false, true,
                    toMM(rPolyLine.GetLineInfo().GetWidth(), rState.mapMode, true));
            return;
        }
        case MetaActionType::POLYGON:
        {
            const auto& rPolygon = static_cast<const MetaPolygonAction&>(rAction);
            basegfx::B2DPolyPolygon aGeometry;
            aGeometry.append(toMM(rPolygon.GetPolygon(), rState.mapMode));
            addPath(aGeometry, rState, true, false, 0.0);
            return;
        }
        case MetaActionType::POLYPOLYGON:
        {
            const auto& rPolyPolygon = static_cast<const MetaPolyPolygonAction&>(rAction);
            addPath(toMM(rPolyPolygon.GetPolyPolygon(), rState.mapMode), rState, true, false, 0.0);
            return;
        }
        case MetaActionType::RECT:
        {
            const basegfx::B2DRange aRange
                = toMM(static_cast<const MetaRectAction&>(rAction).GetRect(), rState.mapMode);
            basegfx::B2DPolyPolygon aGeometry;
            aGeometry.append(basegfx::utils::createPolygonFromRect(aRange));
            addPath(aGeometry, rState, true, false, 0.0);
            return;
        }
        case MetaActionType::ROUNDRECT:
        {
            const auto& rRoundRect = static_cast<const MetaRoundRectAction&>(rAction);
            const basegfx::B2DRange aRange = toMM(rRoundRect.GetRect(), rState.mapMode);
            basegfx::B2DPolyPolygon aGeometry;
            aGeometry.append(basegfx::utils::createPolygonFromRect(
                aRange, std::max(0.0, toMM(rRoundRect.GetHorzRound(), rState.mapMode, false)),
                std::max(0.0, toMM(rRoundRect.GetVertRound(), rState.mapMode, true))));
            addPath(aGeometry, rState, true, false, 0.0);
            return;
        }
        case MetaActionType::ELLIPSE:
        {
            const basegfx::B2DRange aRange
                = toMM(static_cast<const MetaEllipseAction&>(rAction).GetRect(), rState.mapMode);
            const basegfx::B2DPoint aCenter((aRange.getMinX() + aRange.getMaxX()) / 2.0,
                                           (aRange.getMinY() + aRange.getMaxY()) / 2.0);
            basegfx::B2DPolyPolygon aGeometry;
            aGeometry.append(basegfx::utils::createPolygonFromEllipse(
                aCenter, aRange.getWidth() / 2.0, aRange.getHeight() / 2.0));
            addPath(aGeometry, rState, true, false, 0.0);
            return;
        }
        case MetaActionType::ARC:
        case MetaActionType::PIE:
        case MetaActionType::CHORD:
        {
            // VCL records the arc end points rather than angles; rasterise the
            // single primitive instead of approximating the segment.
            tools::Rectangle aRect;
            if (rAction.GetType() == MetaActionType::ARC)
                aRect = static_cast<const MetaArcAction&>(rAction).GetRect();
            else if (rAction.GetType() == MetaActionType::PIE)
                aRect = static_cast<const MetaPieAction&>(rAction).GetRect();
            else
                aRect = static_cast<const MetaChordAction&>(rAction).GetRect();
            GDIMetaFile aSub;
            aSub.AddAction(rAction.Clone());
            aSub.SetPrefMapMode(rState.mapMode);
            rasterize(aSub, toMM(aRect, rState.mapMode), rState, u"arc"_ustr);
            return;
        }
        case MetaActionType::LINE:
        {
            const auto& rLine = static_cast<const MetaLineAction&>(rAction);
            basegfx::B2DPolygon aPolygon;
            aPolygon.append(toMM(rLine.GetStartPoint(), rState.mapMode));
            aPolygon.append(toMM(rLine.GetEndPoint(), rState.mapMode));
            basegfx::B2DPolyPolygon aGeometry;
            aGeometry.append(aPolygon);
            addPath(aGeometry, rState, false, true,
                    toMM(std::max<tools::Long>(1, rLine.GetLineInfo().GetWidth()), rState.mapMode,
                         true));
            return;
        }
        case MetaActionType::TEXT:
        {
            const auto& rText = static_cast<const MetaTextAction&>(rAction);
            addTextObject(rText.GetText().copy(rText.GetIndex(), rText.GetLen()),
                          toMM(rText.GetPoint(), rState.mapMode), {}, rState);
            return;
        }
        case MetaActionType::TEXTARRAY:
        {
            const auto& rArray = static_cast<const MetaTextArrayAction&>(rAction);
            const OUString aText = rArray.GetText().copy(rArray.GetIndex(), rArray.GetLen());
            std::vector<double> aAdvances;
            const KernArray& rDXArray = rArray.GetDXArray();
            if (static_cast<sal_Int32>(rDXArray.size()) == aText.getLength())
            {
                aAdvances.resize(size_t(aText.getLength()));
                for (sal_Int32 i = 0; i < aText.getLength(); ++i)
                    aAdvances[size_t(i)] = toMM(rDXArray[i], rState.mapMode, false);
            }
            addTextObject(aText, toMM(rArray.GetPoint(), rState.mapMode), aAdvances, rState);
            return;
        }
        case MetaActionType::STRETCHTEXT:
        {
            const auto& rText = static_cast<const MetaStretchTextAction&>(rAction);
            const OUString aText = rText.GetText().copy(rText.GetIndex(), rText.GetLen());
            std::vector<double> aAdvances;
            if (!aText.isEmpty())
                aAdvances.assign(size_t(aText.getLength()),
                                 toMM(rText.GetWidth(), rState.mapMode, false) / aText.getLength());
            addTextObject(aText, toMM(rText.GetPoint(), rState.mapMode), aAdvances, rState);
            return;
        }
        case MetaActionType::BMP:
        {
            const auto& rBmp = static_cast<const MetaBmpAction&>(rAction);
            addImageAt(rBmp.GetBitmap(), rBmp.GetPoint(), rState);
            return;
        }
        case MetaActionType::BMPEX:
        {
            const auto& rBmp = static_cast<const MetaBmpExAction&>(rAction);
            addImageAt(rBmp.GetBitmap(), rBmp.GetPoint(), rState);
            return;
        }
        case MetaActionType::BMPSCALE:
        {
            const auto& rBmp = static_cast<const MetaBmpScaleAction&>(rAction);
            addImage(Bitmap(rBmp.GetBitmap()),
                     toMM(tools::Rectangle(rBmp.GetPoint(), rBmp.GetSize()), rState.mapMode),
                     rState);
            return;
        }
        case MetaActionType::BMPEXSCALE:
        {
            const auto& rBmp = static_cast<const MetaBmpExScaleAction&>(rAction);
            addImage(Bitmap(rBmp.GetBitmap()),
                     toMM(tools::Rectangle(rBmp.GetPoint(), rBmp.GetSize()), rState.mapMode),
                     rState);
            return;
        }
        case MetaActionType::BMPSCALEPART:
        {
            const auto& rBmp = static_cast<const MetaBmpScalePartAction&>(rAction);
            Bitmap aBitmap(rBmp.GetBitmap());
            tools::Rectangle aSource(rBmp.GetSrcPoint(), rBmp.GetSrcSize());
            aSource.Intersection(tools::Rectangle(Point(0, 0), aBitmap.GetSizePixel()));
            if (!aSource.IsEmpty())
                aBitmap.Crop(aSource);
            addImage(Bitmap(aBitmap),
                     toMM(tools::Rectangle(rBmp.GetDestPoint(), rBmp.GetDestSize()),
                          rState.mapMode),
                     rState);
            return;
        }
        case MetaActionType::BMPEXSCALEPART:
        {
            const auto& rBmp = static_cast<const MetaBmpExScalePartAction&>(rAction);
            Bitmap aBitmap(rBmp.GetBitmap());
            tools::Rectangle aSource(rBmp.GetSrcPoint(), rBmp.GetSrcSize());
            aSource.Intersection(tools::Rectangle(Point(0, 0), aBitmap.GetSizePixel()));
            if (!aSource.IsEmpty())
                aBitmap.Crop(aSource);
            addImage(aBitmap,
                     toMM(tools::Rectangle(rBmp.GetDestPoint(), rBmp.GetDestSize()),
                          rState.mapMode),
                     rState);
            return;
        }
        case MetaActionType::WALLPAPER:
        {
            const auto& rWallpaper = static_cast<const MetaWallpaperAction&>(rAction);
            const basegfx::B2DRange aRange = toMM(rWallpaper.GetRect(), rState.mapMode);
            const Wallpaper& rFill(rWallpaper.GetWallpaper());
            if (rFill.IsBitmap() && (rFill.GetStyle() == WallpaperStyle::Scale
                                     || rFill.GetStyle() == WallpaperStyle::Center))
            {
                degrade(u"wallpaper"_ustr, u"bitmap page background"_ustr);
                addImage(rFill.GetBitmap(), aRange, rState);
                return;
            }
            MapperState aFill(rState);
            aFill.fillColor = rFill.GetColor();
            basegfx::B2DPolyPolygon aGeometry;
            aGeometry.append(basegfx::utils::createPolygonFromRect(aRange));
            addPath(aGeometry, aFill, true, false, 0.0);
            if (rFill.IsBitmap() || rFill.IsGradient())
                degrade(u"wallpaper"_ustr, u"tiled or gradient page background"_ustr);
            return;
        }
        case MetaActionType::GRADIENT:
        case MetaActionType::GRADIENTEX:
        {
            // A gradient recorded on its own fills the current clip area; OFD
            // gradients are part of a path fill, so rasterise this operation.
            basegfx::B2DRange aRange = clipRange(rState);
            if (!isUsable(aRange) || aRange.isEmpty())
                return;
            GDIMetaFile aSub;
            aSub.AddAction(rAction.Clone());
            aSub.SetPrefMapMode(rState.mapMode);
            rasterize(aSub, aRange, rState, u"gradient-fill"_ustr);
            return;
        }
        case MetaActionType::HATCH:
        case MetaActionType::MASK:
        case MetaActionType::MASKSCALE:
        case MetaActionType::MASKSCALEPART:
        case MetaActionType::EPS:
        {
            GDIMetaFile aSub;
            aSub.AddAction(rAction.Clone());
            aSub.SetPrefMapMode(rState.mapMode);
            basegfx::B2DRange aRange = clipRange(rState);
            if (!isUsable(aRange) || aRange.isEmpty())
                aRange = pageRange();
            rasterize(aSub, aRange, rState, u"unsupported-action"_ustr);
            return;
        }
        case MetaActionType::Transparent:
        {
            const auto& rTransparent = static_cast<const MetaTransparentAction&>(rAction);
            MapperState aState(rState);
            aState.alpha = rState.alpha
                           * (1.0
                              - std::clamp<double>(rTransparent.GetTransparence(), 0.0, 100.0)
                                    / 100.0);
            addPath(toMM(rTransparent.GetPolyPolygon(), rState.mapMode), aState, true, false, 0.0);
            return;
        }
        case MetaActionType::FLOATTRANSPARENT:
        {
            const auto& rTransparent = static_cast<const MetaFloatTransparentAction&>(rAction);
            const ::Gradient& rGradient = rTransparent.GetGradient();
            const ::Color aStart = rGradient.GetStartColor();
            const ::Color aEnd = rGradient.GetEndColor();
            if (aStart == aEnd)
            {
                MapperState aInner(rState);
                aInner.alpha = rState.alpha
                               * (1.0
                                  - std::clamp<double>(255.0 - aStart.GetAlpha(), 0.0, 255.0)
                                        / 255.0);
                const sal_Int32 nBefore = mapped;
                processActions(rTransparent.GetGDIMetaFile(), aInner, nDepth + 1);
                if (mapped - nBefore > 1)
                    degrade(u"transparency"_ustr,
                            u"group transparency applied per object"_ustr);
                return;
            }
            // A transparency gradient cannot be expressed per object.
            rasterize(rTransparent.GetGDIMetaFile(),
                      toMM(tools::Rectangle(rTransparent.GetPoint(), rTransparent.GetSize()),
                           rState.mapMode),
                      rState, u"transparency-gradient"_ustr);
            return;
        }
        default:
            // Unknown drawing operation: keep the page intact and report the
        // operation type once per page.
            degrade(u"unsupported-action-"_ustr
                        + OUString::number(static_cast<sal_Int32>(rAction.GetType())),
                    u"drawing operation "_ustr
                        + OUString::number(static_cast<sal_Int32>(rAction.GetType())));
            return;
    }
}

void MetaFileMapper::Impl::processActions(const GDIMetaFile& rMetaFile, MapperState& rState,
                                          int nDepth)
{
    if (nDepth > 8)
    {
        degrade(u"nesting"_ustr, u"nested drawing operations are too deep"_ustr);
        return;
    }
    const size_t nStackDepth = stateStack.size();
    const size_t nCount = rMetaFile.GetActionSize();
    for (size_t i = 0; i < nCount; ++i)
        processAction(*rMetaFile.GetAction(i), rState, nDepth);
    stateStack.resize(nStackDepth);
}

sal_Int32 MetaFileMapper::map(const GDIMetaFile& rMetaFile)
{
    MapperState aState;
    aState.mapMode = MapMode(MapUnit::Map100thMM);
    m_impl->processActions(rMetaFile, aState, 0);
    SAL_INFO("filter.ofd", "Page " << m_impl->pageIndex + 1 << ": " << m_impl->mapped
                                   << " object(s), " << m_impl->skipped << " skipped, "
                                   << m_impl->statistics.degraded.size() << " degraded kind(s)");
    if (std::getenv("LO_OFD_DEBUG"))
    {
        OStringBuffer aLine("ofd-mapper: actions");
        for (const auto& [nType, nCount] : m_impl->statistics.actions)
            aLine.append(" ").append(OString::number(nType)).append("=").append(
                OString::number(nCount));
        aLine.append(" | mapped=").append(OString::number(m_impl->mapped));
        for (const auto& [rKind, nCount] : m_impl->statistics.degraded)
            aLine.append(" | ").append(OUStringToOString(rKind, RTL_TEXTENCODING_UTF8)).append(
                "=").append(OString::number(nCount));
        fputs(aLine.getStr(), stderr);
        fputc('\n', stderr);
        fflush(stderr);
    }
    return m_impl->mapped;
}

MetaFileMapper::MetaFileMapper(Package& rPackage, sal_Int32 nPageIndex, double nPageWidthMM,
                               double nPageHeightMM)
    : m_impl(std::make_unique<Impl>(rPackage, nPageIndex, nPageWidthMM, nPageHeightMM))
{
}

MetaFileMapper::~MetaFileMapper() = default;
}
