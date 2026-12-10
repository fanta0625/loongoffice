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
#include <o3tl/unit_conversion.hxx>
#include <rtl/math.hxx>
#include <sal/log.hxx>
#include <tools/fract.hxx>
#include <tools/mapunit.hxx>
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
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <optional>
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

/** Font with its height expressed in 1/100 mm.

    VCL interprets a font height as a logical coordinate of the output device
    (see OutputDevice::ImplLogicToDevicePixel), so the metafile records the
    point size in the unit of its map mode.  Writer records the page in twips,
    which is why a 14 pt font is stored as 280; using the number directly as
    1/100 mm would make the text about 43 % of its real size. */
vcl::Font fontToMM(const vcl::Font& rFont, const MapMode& rMapMode)
{
    vcl::Font aFont(rFont);
    aFont.SetFontSize(OutputDevice::LogicToLogic(
        rFont.GetFontSize(), rMapMode, MapMode(MapUnit::Map100thMM)));
    return aFont;
}

/** Converts a VCL DX array (cumulative character positions) into the per
    character advances of OFD's DeltaX.  The last entry of a DX array is the
    right edge of the last character, so the differences cover every character
    including the last one. */
std::vector<double> toAdvances(const std::vector<double>& rPositions, double nUnitMM)
{
    std::vector<double> aAdvances(rPositions.size());
    double nPrevious = 0.0;
    for (size_t i = 0; i < rPositions.size(); ++i)
    {
        const double nPosition = rPositions[i] * nUnitMM;
        aAdvances[i] = nPosition - nPrevious;
        nPrevious = nPosition;
    }
    return aAdvances;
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
    /// Page millimetres of the origin of the device a float transparency group is
    /// replayed on, unset outside of a group.  VCL draws the content of a group
    /// into a buffer that starts at the top left corner of the target rectangle,
    /// so an absolute map mode recorded inside the group is relative to that
    /// corner and not to the origin of the page.
    std::optional<basegfx::B2DPoint> groupOrigin;
};

struct Statistics
{
    std::map<int, sal_Int32> actions;
    std::map<OUString, sal_Int32> degraded;
};

/// Transparency of one mask stop.  VCL paints the mask as a greyscale gradient
/// and turns its luminance into the opacity, so the luminance of a stop scaled
/// by its intensity is the transparency: 0 is opaque, 255 fully transparent.
sal_uInt8 maskTransparency(const ::Color& rColor, sal_uInt16 nIntensity)
{
    return sal_uInt8(std::lround(double(rColor.GetLuminance()) * nIntensity / 100.0));
}

/** Millimetres that one logical unit of a map mode unit covers.  Returns false
    for units that have no size of their own: page pixels depend on the device
    resolution, a relative unit is defined by the map mode it is applied to and
    the system fonts depend on the system. */
bool mapUnitToMM(MapUnit eUnit, double& rMMPerUnit)
{
    switch (eUnit)
    {
        case MapUnit::MapPixel:
        case MapUnit::MapRelative:
        case MapUnit::MapSysFont:
        case MapUnit::MapAppFont:
            return false;
        default:
            break;
    }
    const auto [nMul, nDiv]
        = o3tl::getConversionMulDiv(MapToO3tlLength(eUnit), o3tl::Length::mm100);
    if (nMul == 0 || nDiv == 0)
        return false;
    rMMPerUnit = double(nMul) / double(nDiv) * constMMPerLogical;
    return rMMPerUnit > 0.0;
}

/** Map mode that replays the content metafile of a float transparency group in
    page coordinates.

    GDIMetaFile::Play(rOut, rPos, rSize) - the way VCL plays the content of a
    MetaFloatTransparentAction - maps the preferred origin of the metafile onto
    the target origin and its preferred size onto the target size; the preferred
    scale is not part of that mapping, because the preferred size is scaled as a
    whole.  Expressing the same mapping as a map mode keeps every recorded
    drawing operation of the group in its own coordinate system, including font
    sizes, line widths and the clip areas of the group.

    Returns false when the mapping is not available, for example for a metafile
    that only has a pixel based preferred size. */
bool groupMapMode(const GDIMetaFile& rMetaFile, const tools::Rectangle& rTarget,
                  const MapMode& rPageMode, MapMode& rResult)
{
    const MapMode aPrefMapMode(rMetaFile.GetPrefMapMode());
    const MapUnit eUnit = aPrefMapMode.GetMapUnit();
    double nMMPerUnit = 0.0;
    if (!mapUnitToMM(eUnit, nMMPerUnit))
        return false;

    const Size aPrefSize = rMetaFile.GetPrefSize();
    if (aPrefSize.Width() <= 0 || aPrefSize.Height() <= 0)
        return false;

    const basegfx::B2DRange aTarget = toMM(rTarget, rPageMode);
    if (!isUsable(aTarget) || aTarget.getWidth() <= 0.0 || aTarget.getHeight() <= 0.0)
        return false;

    // Millimetres that one logical unit of the group covers once its preferred
    // size is scaled onto the target rectangle.  The preferred scale of the
    // metafile is deliberately not used, see above.
    const double nGroupMMPerUnitX = aTarget.getWidth() / aPrefSize.Width();
    const double nGroupMMPerUnitY = aTarget.getHeight() / aPrefSize.Height();

    // The origin of a map mode is expressed in its own logical units, so the
    // target origin is converted back and the preferred origin removed.  It is
    // an integer, which keeps the position within half a logical unit of the
    // group (0.01 mm for the usual 1/100 mm coordinates).
    const Point aPrefOrigin = aPrefMapMode.GetOrigin();
    const double nOriginX = aTarget.getMinX() / nGroupMMPerUnitX - aPrefOrigin.X();
    const double nOriginY = aTarget.getMinY() / nGroupMMPerUnitY - aPrefOrigin.Y();

    rResult = MapMode(eUnit,
                      Point(tools::Long(std::lround(nOriginX)),
                            tools::Long(std::lround(nOriginY))),
                      Fraction(nGroupMMPerUnitX / nMMPerUnit),
                      Fraction(nGroupMMPerUnitY / nMMPerUnit));
    return true;
}

/// True when two objects of a transparency group cover each other, so that
/// blending them one by one would differ from blending the group.
bool anyOverlap(const std::vector<basegfx::B2DRange>& rRanges)
{
    for (size_t i = 0; i < rRanges.size(); ++i)
    {
        if (!isUsable(rRanges[i]) || rRanges[i].isEmpty())
            continue;
        for (size_t j = i + 1; j < rRanges.size(); ++j)
        {
            if (!isUsable(rRanges[j]) || rRanges[j].isEmpty())
                continue;
            if (rRanges[i].overlapsMore(rRanges[j]))
                return true;
        }
    }
    return false;
}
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
    /// Set while the objects of a transparency group are only counted and their
    /// ranges collected, so that the group can be mapped as one composite.
    bool dryRun = false;
    std::vector<basegfx::B2DRange> objectRanges;
    /// Set when the map mode of a probed group cannot be resolved, so that the
    /// group is replayed as a whole instead of mapping its objects.
    bool groupUnmappable = false;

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

    /** In a dry run the object is not emitted, only its page range is recorded.
        Returns true when the caller must not emit the object. */
    bool collectOnly(const basegfx::B2DRange& rRange)
    {
        if (!dryRun)
            return false;
        objectRanges.push_back(rRange);
        ++mapped;
        return true;
    }

    /** Replays recorded drawing operations into an image with the real alpha of
        the rendering.  Only used for operations OFD cannot express as vector
        objects; the replay goes through the same output device code as VCL, so
        gradients, masks and group transparency keep their real appearance. */
    void rasterizeInto(basegfx::B2DRange aTarget, const MapperState& rState,
                       std::u16string_view rKind,
                       const std::function<void(OutputDevice&)>& rReplay)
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
        if (collectOnly(aTarget))
            return;

        // Keep a single fallback bounded, so that an unexpected effect cannot
        // turn a whole page into a large bitmap.
        constexpr double constMaxPixels = 2048.0 * 2048.0;
        double nPixelsPerMM = constRasterDPI / 25.4;
        double nWidth = aTarget.getWidth() * nPixelsPerMM;
        double nHeight = aTarget.getHeight() * nPixelsPerMM;
        if (nWidth * nHeight > constMaxPixels)
        {
            const double nFactor = std::sqrt(constMaxPixels / (nWidth * nHeight));
            nPixelsPerMM *= nFactor;
            nWidth *= nFactor;
            nHeight *= nFactor;
        }
        const sal_Int32 nPixelsX = std::max<sal_Int32>(1, std::lround(nWidth));
        const sal_Int32 nPixelsY = std::max<sal_Int32>(1, std::lround(nHeight));
        const sal_Int32 nDPI = std::max<sal_Int32>(1, std::lround(nPixelsPerMM * 25.4));

        ScopedVclPtrInstance<VirtualDevice> aDevice(DeviceFormat::WITH_ALPHA);
        aDevice->SetOutputSizePixel(Size(nPixelsX, nPixelsY));
        // One millimetre of the page must cover nPixelsPerMM pixels.  The map
        // mode of the recording already describes the logical units, so only the
        // difference to the device resolution is applied, and the target
        // rectangle becomes the origin of the image.
        const MapMode aRecorded(rState.mapMode);
        const MapMode aOriginFree(aRecorded.GetMapUnit(), Point(), aRecorded.GetScaleX(),
                                  aRecorded.GetScaleY());
        const Point aOrigin = OutputDevice::LogicToLogic(
            Point(tools::Long(std::lround(aTarget.getMinX() * 100.0)),
                  tools::Long(std::lround(aTarget.getMinY() * 100.0))),
            MapMode(MapUnit::Map100thMM), aOriginFree);
        const Fraction aDpiFactor(nDPI, aDevice->GetDPIX());
        aDevice->SetMapMode(MapMode(aRecorded.GetMapUnit(), Point(-aOrigin.X(), -aOrigin.Y()),
                                   aRecorded.GetScaleX() * aDpiFactor,
                                   aRecorded.GetScaleY() * aDpiFactor));
        aDevice->SetBackground(Wallpaper(COL_TRANSPARENT));
        aDevice->Erase();
        {
            // The push/pop keeps the colours and the clip of the device out of
            // the image.
            auto popIt = aDevice->ScopedPush();
            rReplay(*aDevice);
        }

        // Read the result in device pixels: the replay map mode is not the
        // pixel coordinate system of the device.
        aDevice->SetMapMode(MapMode(MapUnit::MapPixel));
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
        aObject.clips = localClips(rState, aObject.placement);
        package.addImage(aObject);
        ++mapped;
    }

    /** Fallback for one recorded operation OFD cannot express. */
    void rasterizeAction(const MetaAction& rAction, const basegfx::B2DRange& rTarget,
                         const MapperState& rState, std::u16string_view rKind)
    {
        rasterizeInto(rTarget, rState, rKind, [&rAction](OutputDevice& rDevice) {
            // A replay of the recorded action applies the outer mask, the
            // position and the size of the operation.
            const_cast<MetaAction&>(rAction).Execute(&rDevice);
        });
    }

    /** Rasterises a recorded sub-metafile into an image object. */
    void rasterize(const GDIMetaFile& rMetaFile, const basegfx::B2DRange& rTarget,
                   const MapperState& rState, std::u16string_view rKind)
    {
        rasterizeInto(rTarget, rState, rKind, [&rMetaFile](OutputDevice& rDevice) {
            for (size_t i = 0; i < rMetaFile.GetActionSize(); ++i)
            {
                MetaAction* pAction = rMetaFile.GetAction(i);
                if (pAction)
                    pAction->Execute(&rDevice);
            }
        });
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

        if (collectOnly(aRange))
            return;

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

    void addImage(Bitmap aBitmap, const basegfx::B2DRange& rTarget, const MapperState& rState,
                  bool bFlipX = false, bool bFlipY = false)
    {
        if (aBitmap.IsEmpty() || !isUsable(rTarget) || rTarget.isEmpty())
            return;
        basegfx::B2DRange aTarget = rTarget;
        const basegfx::B2DRange aClip = clipRange(rState);
        const bool bClipped = isUsable(aClip) && !aClip.isEmpty() && !aClip.isInside(aTarget);
        if (bClipped)
        {
            basegfx::B2DRange aVisible(rTarget);
            aVisible.intersect(aClip);
            if (!isUsable(aVisible) || aVisible.isEmpty())
            {
                ++skipped;
                return;
            }
            aTarget = aVisible;
        }
        if (aTarget.getWidth() < 0.02 || aTarget.getHeight() < 0.02)
        {
            ++skipped;
            return;
        }

        // VCL records a mirrored bitmap as a negative destination size (see
        // AdjustTwoRect()).  OFD has no negative CTM here, so crop the source
        // to the part that stays visible and mirror the pixels instead.  A
        // clipped image must crop the source range through the same flip,
        // otherwise a mirrored image shows the wrong half of its content.
        if (bClipped || bFlipX || bFlipY)
        {
            const Size aSize = aBitmap.GetSizePixel();
            if (aSize.Width() > 1 && aSize.Height() > 1 && rTarget.getWidth() > 0.0
                && rTarget.getHeight() > 0.0)
            {
                double nLeft = (aTarget.getMinX() - rTarget.getMinX()) / rTarget.getWidth();
                double nRight = (aTarget.getMaxX() - rTarget.getMinX()) / rTarget.getWidth();
                double nTop = (aTarget.getMinY() - rTarget.getMinY()) / rTarget.getHeight();
                double nBottom = (aTarget.getMaxY() - rTarget.getMinY()) / rTarget.getHeight();
                if (bFlipX)
                {
                    const double nOldLeft = nLeft;
                    nLeft = 1.0 - nRight;
                    nRight = 1.0 - nOldLeft;
                }
                if (bFlipY)
                {
                    const double nOldTop = nTop;
                    nTop = 1.0 - nBottom;
                    nBottom = 1.0 - nOldTop;
                }
                nLeft = std::clamp(nLeft, 0.0, 1.0);
                nRight = std::clamp(nRight, 0.0, 1.0);
                nTop = std::clamp(nTop, 0.0, 1.0);
                nBottom = std::clamp(nBottom, 0.0, 1.0);
                tools::Rectangle aSource(
                    Point(tools::Long(std::floor(nLeft * aSize.Width())),
                          tools::Long(std::floor(nTop * aSize.Height()))),
                    Size(tools::Long(std::ceil((nRight - nLeft) * aSize.Width())),
                         tools::Long(std::ceil((nBottom - nTop) * aSize.Height()))));
                aSource.Intersection(tools::Rectangle(Point(0, 0), aSize));
                if (!aSource.IsEmpty())
                    aBitmap.Crop(aSource);
                else
                {
                    ++skipped;
                    return;
                }
            }
        }
        if (bFlipX)
            aBitmap.Mirror(BmpMirrorFlags::Horizontal);
        if (bFlipY)
            aBitmap.Mirror(BmpMirrorFlags::Vertical);

        if (collectOnly(aTarget))
            return;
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
    bool applyMapMode(const MapMode& rRecorded, MapperState& rState);
    void processActions(const GDIMetaFile& rMetaFile, MapperState& rState, int nDepth);
    void processAction(const MetaAction& rAction, MapperState& rState, int nDepth);
};

/** Applies a map mode recorded in the metafile to the state of the replay.

    VCL executes MetaMapModeAction as OutputDevice::SetMapMode(), so a map mode
    of an absolute unit replaces the map mode the replay started with.  Inside a
    transparency group that start is the mapping of the group onto the page, but
    the device of the group keeps its own origin, so only the scaling of the
    group is lost - see the groupOrigin member.

    A MapUnit::MapRelative map mode is relative to the current one and keeps its
    unit: OutputDevice::SetMapMode() multiplies the scale of the current map mode
    by the relative scale and divides the origin of the current map mode by it
    before it adds the recorded origin.  The page position of everything drawn
    with the current map mode is therefore the base of the relative one, and the
    recorded coordinates become finer or coarser by its scale.

    Returns false when the map mode has no usable mapping. */
bool MetaFileMapper::Impl::applyMapMode(const MapMode& rRecorded, MapperState& rState)
{
    const MapUnit eUnit = rRecorded.GetMapUnit();
    if (eUnit != MapUnit::MapRelative)
    {
        if (!rState.groupOrigin)
        {
            rState.mapMode = rRecorded;
            return true;
        }
        double nMMPerUnit = 0.0;
        const double nScaleX = static_cast<double>(rRecorded.GetScaleX());
        const double nScaleY = static_cast<double>(rRecorded.GetScaleY());
        if (!mapUnitToMM(eUnit, nMMPerUnit) || nScaleX == 0.0 || nScaleY == 0.0)
            return false;
        // The recorded origin is relative to the origin of the device the group
        // is replayed on, which is the top left corner of its buffer in page
        // millimetres.  The origin of a map mode is expressed in its own logical
        // units, so the corner is converted back through the new mapping.
        const Point aRecorded(rRecorded.GetOrigin());
        rState.mapMode
            = MapMode(eUnit,
                      Point(tools::Long(std::lround(rState.groupOrigin->getX()
                                                    / (nMMPerUnit * nScaleX)
                                                    + aRecorded.X())),
                            tools::Long(std::lround(rState.groupOrigin->getY()
                                                    / (nMMPerUnit * nScaleY)
                                                    + aRecorded.Y()))),
                      rRecorded.GetScaleX(), rRecorded.GetScaleY());
        return true;
    }

    const Fraction aRelativeX(rRecorded.GetScaleX());
    const Fraction aRelativeY(rRecorded.GetScaleY());
    if (aRelativeX.GetNumerator() == 0 || aRelativeY.GetNumerator() == 0)
        return false;
    const MapMode aCurrent(rState.mapMode);
    if (aCurrent.GetMapUnit() == MapUnit::MapRelative)
        return false;
    const Point aOrigin(aCurrent.GetOrigin());
    const Point aRecorded(rRecorded.GetOrigin());
    const Fraction aOriginX = Fraction(aOrigin.X()) / aRelativeX + Fraction(aRecorded.X());
    const Fraction aOriginY = Fraction(aOrigin.Y()) / aRelativeY + Fraction(aRecorded.Y());
    rState.mapMode = MapMode(
        aCurrent.GetMapUnit(),
        Point(tools::Long(std::lround(static_cast<double>(aOriginX))),
              tools::Long(std::lround(static_cast<double>(aOriginY)))),
        aCurrent.GetScaleX() * aRelativeX, aCurrent.GetScaleY() * aRelativeY);
    return true;
}

void MetaFileMapper::Impl::addGlyphOutlines(const OUString& rText,
                                            const basegfx::B2DPoint& rBaseline,
                                            const MapperState& rState)
{
    ScopedVclPtrInstance<VirtualDevice> aDevice;
    aDevice->SetMapMode(MapMode(MapUnit::Map100thMM));
    vcl::Font aFont(fontToMM(rState.font, rState.mapMode));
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
    const vcl::Font aMMFont = fontToMM(rFont, rState.mapMode);
    aDevice->SetFont(aMMFont);
    const FontMetric aMetric = aDevice->GetFontMetric();
    const double nAscent = std::abs(aMetric.GetAscent()) * constMMPerLogical;
    const double nDescent = std::abs(aMetric.GetDescent()) * constMMPerLogical;
    const double nSize = std::abs(aMMFont.GetFontSize().Height()) * constMMPerLogical;
    if (nSize <= 0.0)
        return;

    std::vector<double> aAdvances = rAdvances;
    if (aAdvances.size() != static_cast<size_t>(rText.getLength()))
    {
        KernArray aPositions;
        aDevice->GetTextArray(rText, &aPositions);
        aAdvances = toAdvances(aPositions, constMMPerLogical);
        aAdvances.resize(static_cast<size_t>(rText.getLength()), 0.0);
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
    if (collectOnly(basegfx::B2DRange(aPlacement.x, aPlacement.y, aPlacement.x + aPlacement.width,
                                      aPlacement.y + aPlacement.height)))
        return;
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
        {
            const auto& rMapMode = static_cast<const MetaMapModeAction&>(rAction);
            if (!applyMapMode(rMapMode.GetMapMode(), rState))
            {
                if (rState.groupOrigin)
                {
                    groupUnmappable = true;
                    return;
                }
                degrade(u"mapmode"_ustr,
                        u"the map mode of the recording has no usable scale"_ustr);
            }
            return;
        }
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
        {
            // OutputDevice::SetLineColor() without a colour records "no line"
            // with a black placeholder colour; the flag, not the colour,
            // decides whether the line is painted.
            const auto& rLine = static_cast<const MetaLineColorAction&>(rAction);
            rState.lineColor = rLine.IsSetting() ? rLine.GetColor() : COL_TRANSPARENT;
            return;
        }
        case MetaActionType::FILLCOLOR:
        {
            const auto& rFill = static_cast<const MetaFillColorAction&>(rAction);
            rState.fillColor = rFill.IsSetting() ? rFill.GetColor() : COL_TRANSPARENT;
            return;
        }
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
                std::vector<double> aPositions(size_t(aText.getLength()));
                for (sal_Int32 i = 0; i < aText.getLength(); ++i)
                    aPositions[size_t(i)] = toMM(rDXArray[i], rState.mapMode, false);
                aAdvances = toAdvances(aPositions, 1.0);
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
            const Size aSize = rBmp.GetSize();
            addImage(Bitmap(rBmp.GetBitmap()),
                     toMM(tools::Rectangle(rBmp.GetPoint(), aSize), rState.mapMode), rState,
                     aSize.Width() < 0, aSize.Height() < 0);
            return;
        }
        case MetaActionType::BMPEXSCALE:
        {
            const auto& rBmp = static_cast<const MetaBmpExScaleAction&>(rAction);
            const Size aSize = rBmp.GetSize();
            addImage(Bitmap(rBmp.GetBitmap()),
                     toMM(tools::Rectangle(rBmp.GetPoint(), aSize), rState.mapMode), rState,
                     aSize.Width() < 0, aSize.Height() < 0);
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
            const Size aDestSize = rBmp.GetDestSize();
            addImage(Bitmap(aBitmap),
                     toMM(tools::Rectangle(rBmp.GetDestPoint(), aDestSize), rState.mapMode),
                     rState, aDestSize.Width() < 0, aDestSize.Height() < 0);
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
            const Size aDestSize = rBmp.GetDestSize();
            addImage(aBitmap,
                     toMM(tools::Rectangle(rBmp.GetDestPoint(), aDestSize), rState.mapMode),
                     rState, aDestSize.Width() < 0, aDestSize.Height() < 0);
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
            // VCL masks the group with a greyscale gradient: the luminance of a
            // stop scaled by its intensity is the transparency of that stop, so
            // a uniform mask can be expressed as an alpha value.
            const sal_uInt8 nStartTransparency
                = maskTransparency(rGradient.GetStartColor(), rGradient.GetStartIntensity());
            const sal_uInt8 nEndTransparency
                = maskTransparency(rGradient.GetEndColor(), rGradient.GetEndIntensity());
            const tools::Rectangle aTarget(rTransparent.GetPoint(), rTransparent.GetSize());
            const basegfx::B2DRange aGroupRange = toMM(aTarget, rState.mapMode);
            const bool bUniform = nStartTransparency == nEndTransparency
                                  && !rTransparent.getSVGTransparencyColorStops();
            if (bUniform)
            {
                MapMode aGroupMapMode;
                if (!groupMapMode(rTransparent.GetGDIMetaFile(), aTarget, rState.mapMode,
                                  aGroupMapMode))
                {
                    degrade(u"transparency-group"_ustr,
                            u"the transparent group has no preferred size that could be scaled "
                            u"onto its target rectangle, so it is rasterised"_ustr);
                    rasterizeAction(rAction, aGroupRange, rState, u"transparency-fallback"_ustr);
                    return;
                }

                // VCL replays the content of the group on a buffer that covers the
                // target rectangle intersected with the page and with the clip of
                // the recording, and clips the content of the group to it.  The
                // origin of that buffer is the corner an absolute map mode inside
                // the group refers to, see applyMapMode().
                basegfx::B2DRange aBuffer = toMM(aTarget, rState.mapMode);
                const basegfx::B2DRange aVisible = clipRange(rState);
                if (isUsable(aVisible) && !aVisible.isEmpty())
                    aBuffer.intersect(aVisible);
                if (!isUsable(aBuffer) || aBuffer.isEmpty())
                    return; // nothing of the group is inside the page

                // The clip areas of the outer recording are page coordinates; the
                // group content is clipped in the same space, and a clip recorded
                // inside the group is converted with the map mode of the group.
                MapperState aGroup(rState);
                aGroup.mapMode = aGroupMapMode;
                aGroup.groupOrigin = basegfx::B2DPoint(aBuffer.getMinX(), aBuffer.getMinY());
                {
                    basegfx::B2DPolyPolygon aGroupClip;
                    aGroupClip.append(basegfx::utils::createPolygonFromRect(aBuffer));
                    aGroup.clip.push_back(std::move(aGroupClip));
                }

                // Count the objects of the group and find out whether they
                // overlap: a uniform mask applied to every object gives the same
                // result as the group composite as long as they do not cover
                // each other, and keeps the group as vector objects.  The probe
                // uses the same state as the real pass, so the ranges are the
                // page ranges the objects will really cover.
                const sal_Int32 nMappedBefore = mapped;
                const sal_Int32 nSkippedBefore = skipped;
                const bool bWasDryRun = dryRun;
                const bool bWasUnmappable = groupUnmappable;
                std::vector<basegfx::B2DRange> aOuterRanges;
                aOuterRanges.swap(objectRanges);
                dryRun = true;
                groupUnmappable = false;
                {
                    MapperState aProbe(aGroup);
                    processActions(rTransparent.GetGDIMetaFile(), aProbe, nDepth + 1);
                }
                std::vector<basegfx::B2DRange> aRanges;
                aRanges.swap(objectRanges);
                const bool bUnmappable = groupUnmappable;
                groupUnmappable = bWasUnmappable;
                dryRun = bWasDryRun;
                objectRanges.swap(aOuterRanges);
                mapped = nMappedBefore;
                skipped = nSkippedBefore;

                if (!bUnmappable)
                {
                    if (aRanges.empty())
                    {
                        // Nothing to draw: the group did not record any object.
                        return;
                    }
                    if (!anyOverlap(aRanges))
                    {
                        MapperState aInner(aGroup);
                        aInner.alpha
                            = rState.alpha * (1.0 - double(nStartTransparency) / 255.0);
                        processActions(rTransparent.GetGDIMetaFile(), aInner, nDepth + 1);
                        return;
                    }
                    degrade(u"transparency-group"_ustr,
                            u"overlapping objects of a transparent group are composited before the "
                            u"transparency is applied, so the group is rasterised"_ustr);
                }
                else
                {
                    degrade(u"transparency-group"_ustr,
                            u"a map mode inside the transparent group cannot be mapped onto the "
                            u"page, so the group is rasterised"_ustr);
                }
            }
            else
            {
                degrade(u"transparency-gradient"_ustr,
                        u"a transparency gradient has no vector counterpart in OFD and is "
                        u"replayed into an image"_ustr);
            }
            // Replay the complete operation, including the inner metafile, the
            // outer mask, the position and the size.
            rasterizeAction(rAction, aGroupRange, rState, u"transparency-fallback"_ustr);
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
