/* -*- Mode: C++; tab-width: 4; indent-tabs-mode: nil; c-basic-offset: 4 -*- */
/*
 * This file is part of the LibreOffice project.
 *
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */

#include <sal/config.h>

#include "metafilemapper.hxx"
#include "zipreader.hxx"

#include <filter/ofd/OfdPackage.hxx>

#include <tools/degree.hxx>
#include <tools/fract.hxx>
#include <tools/mapunit.hxx>
#include <tools/poly.hxx>
#include <tools/stream.hxx>
#include <unotools/tempfile.hxx>
#include <vcl/bitmap.hxx>
#include <vcl/BitmapReadAccess.hxx>
#include <vcl/BitmapWriteAccess.hxx>
#include <vcl/filter/PngImageReader.hxx>
#include <vcl/gdimtf.hxx>
#include <vcl/gradient.hxx>
#include <vcl/hatch.hxx>
#include <vcl/metaact.hxx>
#include <vcl/region.hxx>
#include <vcl/outdev.hxx>
#include <vcl/vclptr.hxx>
#include <vcl/virdev.hxx>

#include <test/bootstrapfixture.hxx>

#include <cppunit/extensions/HelperMacros.h>

#include <cctype>
#include <string>
#include <string_view>
#include <vector>

namespace
{
struct Boundary
{
    double x = 0.0;
    double y = 0.0;
    double width = 0.0;
    double height = 0.0;
};

std::vector<double> numbers(std::string_view rText)
{
    std::vector<double> aValues;
    size_t nPosition = 0;
    while (nPosition < rText.size())
    {
        while (nPosition < rText.size()
               && !std::isdigit(static_cast<unsigned char>(rText[nPosition]))
               && rText[nPosition] != '-' && rText[nPosition] != '+')
            ++nPosition;
        const size_t nStart = nPosition;
        while (nPosition < rText.size()
               && (std::isdigit(static_cast<unsigned char>(rText[nPosition]))
                   || rText[nPosition] == '.' || rText[nPosition] == '-' || rText[nPosition] == '+'
                   || rText[nPosition] == 'e' || rText[nPosition] == 'E'))
            ++nPosition;
        if (nStart == nPosition)
            break;
        aValues.push_back(std::stod(std::string(rText.substr(nStart, nPosition - nStart))));
    }
    return aValues;
}

/// Numbers of the quoted attribute rName, nOccurrence starting at 0.
std::vector<double> attribute(const std::string& rXml, std::string_view rName,
                              size_t nOccurrence = 0)
{
    const std::string aSearch = std::string(rName) + "=\"";
    size_t nPosition = 0;
    for (size_t nFound = 0; nFound <= nOccurrence; ++nFound)
    {
        nPosition = rXml.find(aSearch, nPosition);
        if (nPosition == std::string::npos)
            return {};
        nPosition += aSearch.size();
    }
    const size_t nEnd = rXml.find('"', nPosition);
    if (nEnd == std::string::npos)
        return {};
    return numbers(std::string_view(rXml).substr(nPosition, nEnd - nPosition));
}

/// Text of the first <ofd:Name>...</ofd:Name> element of a page.
std::string elementText(const std::string& rXml, std::string_view rName)
{
    const std::string aOpen = "<ofd:" + std::string(rName);
    const size_t nStart = rXml.find(aOpen);
    if (nStart == std::string::npos)
        return {};
    const std::string aClose = "</ofd:" + std::string(rName) + ">";
    size_t nEnd = rXml.find(aClose, nStart);
    if (nEnd == std::string::npos)
        return {};
    nEnd += aClose.size();
    return rXml.substr(nStart, nEnd - nStart);
}

size_t countOf(const std::string& rText, std::string_view rNeedle)
{
    size_t nCount = 0;
    for (size_t nPosition = rText.find(rNeedle); nPosition != std::string::npos;
         nPosition = rText.find(rNeedle, nPosition + 1))
        ++nCount;
    return nCount;
}

/// Boundary attributes of every image object in a page.
std::vector<Boundary> imageBoundaries(const std::string& rPage)
{
    std::vector<Boundary> aBoundaries;
    constexpr std::string_view aTag = "<ofd:ImageObject";
    size_t nPosition = 0;
    while ((nPosition = rPage.find(aTag, nPosition)) != std::string::npos)
    {
        const size_t nEnd = rPage.find('>', nPosition);
        if (nEnd == std::string::npos)
            break;
        const std::string_view aTagText(rPage.data() + nPosition, nEnd - nPosition);
        const size_t nBoundary = aTagText.find("Boundary=\"");
        if (nBoundary != std::string_view::npos)
        {
            const size_t nValue = nBoundary + std::string_view("Boundary=\"").size();
            const size_t nValueEnd = aTagText.find('"', nValue);
            if (nValueEnd != std::string_view::npos)
            {
                const std::vector<double> aValues
                    = numbers(aTagText.substr(nValue, nValueEnd - nValue));
                if (aValues.size() == 4)
                    aBoundaries.push_back({ aValues[0], aValues[1], aValues[2], aValues[3] });
            }
        }
        nPosition = nEnd;
    }
    return aBoundaries;
}

/// Boundary of the first path object of a page.
Boundary pathBoundary(const std::string& rPage)
{
    Boundary aBoundary;
    const size_t nStart = rPage.find("<ofd:PathObject");
    if (nStart == std::string::npos)
        return aBoundary;
    const size_t nEnd = rPage.find('>', nStart);
    if (nEnd == std::string::npos)
        return aBoundary;
    const std::vector<double> aValues
        = attribute(rPage.substr(nStart, nEnd - nStart), "Boundary");
    if (aValues.size() == 4)
        aBoundary = { aValues[0], aValues[1], aValues[2], aValues[3] };
    return aBoundary;
}

/// One parsed ofd:AxialShd / ofd:RadialShd of a page.
struct Shading
{
    bool found = false;
    bool radial = false;
    std::vector<double> start;
    std::vector<double> end;
    double startRadius = -1.0;
    double endRadius = -1.0;
    /// One entry per stop: the offset and the colour channels.
    std::vector<double> offsets;
    std::vector<std::vector<double>> colors;
};

Shading parseShading(const std::string& rPage)
{
    Shading aShading;
    std::string aText = elementText(rPage, "RadialShd");
    if (!aText.empty())
        aShading.radial = true;
    else
        aText = elementText(rPage, "AxialShd");
    if (aText.empty())
        return aShading;
    aShading.found = true;
    aShading.start = attribute(aText, "StartPoint");
    aShading.end = attribute(aText, "EndPoint");
    if (aShading.radial)
    {
        const std::vector<double> aStartRadius = attribute(aText, "StartRadius");
        const std::vector<double> aEndRadius = attribute(aText, "EndRadius");
        if (!aStartRadius.empty())
            aShading.startRadius = aStartRadius[0];
        if (!aEndRadius.empty())
            aShading.endRadius = aEndRadius[0];
    }
    for (size_t i = 0;; ++i)
    {
        const std::vector<double> aOffset = attribute(aText, "Position", i);
        if (aOffset.empty())
            break;
        aShading.offsets.push_back(aOffset[0]);
        aShading.colors.push_back(attribute(aText, "Value", i));
    }
    return aShading;
}

std::string exportPackage(const GDIMetaFile& rPage,
                          std::vector<filter::ofd::Package::Warning>* pWarnings = nullptr)
{
    utl::TempFileNamed aTarget;
    aTarget.EnableKillingFile();

    filter::ofd::Package aPackage;
    aPackage.startPage(210.0, 297.0);
    filter::ofd::MetaFileMapper aMapper(aPackage, 0, 210.0, 297.0);
    aMapper.map(rPage);
    aPackage.endPage();
    if (pWarnings)
        *pWarnings = aPackage.getWarnings();

    OUString aError;
    if (!aPackage.store(aTarget.GetURL(), aError))
        return {};

    std::string aPackageContent;
    if (!ofdtest::readAll(aTarget.GetURL(), aPackageContent))
        return {};
    return aPackageContent;
}

Gradient linearGradient(Degree10 nAngle = Degree10(0))
{
    Gradient aGradient(css::awt::GradientStyle::GradientStyle_LINEAR, ::Color(0xff, 0x00, 0x00),
                       ::Color(0x00, 0x00, 0xff));
    aGradient.SetAngle(nAngle);
    return aGradient;
}

Gradient styleGradient(css::awt::GradientStyle eStyle)
{
    Gradient aGradient(eStyle, ::Color(0xff, 0x00, 0x00), ::Color(0x00, 0x00, 0xff));
    aGradient.SetAngle(Degree10(0));
    return aGradient;
}

/// Records one gradient in 1/100 mm, optionally behind a rectangular clip and
/// with a translated map mode like a chart does for its contents.
GDIMetaFile gradientPage(const tools::Rectangle& rRect, const Gradient& rGradient,
                         const Point& rOrigin = Point(),
                         const tools::Rectangle* pClip = nullptr)
{
    ScopedVclPtrInstance<VirtualDevice> aDevice;
    aDevice->SetOutputSizePixel(Size(1200, 1200));

    GDIMetaFile aPage;
    aPage.Record(aDevice.get());
    aDevice->Push();
    aDevice->SetMapMode(MapMode(MapUnit::Map100thMM, rOrigin, Fraction(1), Fraction(1)));
    if (pClip)
        aDevice->IntersectClipRegion(vcl::Region(*pClip));
    aDevice->DrawGradient(rRect, rGradient);
    aDevice->Pop();
    aPage.Stop();
    return aPage;
}

/// A polygon or poly-polygon from rings of points in 1/100 mm.
tools::PolyPolygon polyPolygon(const std::vector<std::vector<Point>>& rRings)
{
    tools::PolyPolygon aPolyPoly;
    for (const auto& rRing : rRings)
    {
        tools::Polygon aPolygon(sal_uInt16(rRing.size()), rRing.data());
        aPolyPoly.Insert(aPolygon);
    }
    return aPolyPoly;
}

/** A page with one polygon gradient.  VCL records such a gradient as an XGRAD
    sequence with a GRADIENTEX action for the polygon. */
GDIMetaFile gradientExPage(const tools::PolyPolygon& rPolyPoly, const Gradient& rGradient,
                           const Point& rOrigin = Point(),
                           const tools::Rectangle* pClip = nullptr)
{
    ScopedVclPtrInstance<VirtualDevice> aDevice;
    aDevice->SetOutputSizePixel(Size(1200, 1200));

    GDIMetaFile aPage;
    aPage.Record(aDevice.get());
    aDevice->Push();
    aDevice->SetMapMode(MapMode(MapUnit::Map100thMM, rOrigin, Fraction(1), Fraction(1)));
    if (pClip)
        aDevice->IntersectClipRegion(vcl::Region(*pClip));
    aDevice->DrawGradient(rPolyPoly, rGradient);
    aDevice->Pop();
    aPage.Stop();
    return aPage;
}

/// The triangle (10,10) (50,10) (30,40) mm, whose bounding box is 40 x 30 mm.
tools::PolyPolygon trianglePolygon()
{
    return polyPolygon({ { Point(1000, 1000), Point(5000, 1000), Point(3000, 4000) } });
}

/// A square with a square hole: (10,10)..(50,40) with (20,20)..(40,30) cut out.
tools::PolyPolygon polygonWithHole()
{
    return polyPolygon({ { Point(1000, 1000), Point(5000, 1000), Point(5000, 4000),
                           Point(1000, 4000) },
                         { Point(2000, 2000), Point(4000, 2000), Point(4000, 3000),
                           Point(2000, 3000) } });
}

/// A five pointed star around (30,25) mm, outer radius 20 mm, inner 8 mm.
tools::PolyPolygon starPolygon()
{
    constexpr double constCenterX = 3000.0;
    constexpr double constCenterY = 2500.0;
    std::vector<Point> aPoints;
    for (int i = 0; i < 10; ++i)
    {
        const double fRadius = i % 2 == 0 ? 2000.0 : 800.0;
        // The first point is the top tip; Y grows downwards, so the angle turns
        // clockwise on the page.
        const double fAngle = -M_PI / 2.0 + i * M_PI / 5.0;
        aPoints.emplace_back(tools::Long(std::lround(constCenterX + fRadius * std::cos(fAngle))),
                             tools::Long(std::lround(constCenterY + fRadius * std::sin(fAngle))));
    }
    return polyPolygon({ aPoints });
}

/// Abbreviated data of the first path object of a page.
std::string abbreviatedData(const std::string& rPage)
{
    return elementText(rPage, "AbbreviatedData");
}
GDIMetaFile hatchPage()
{
    ScopedVclPtrInstance<VirtualDevice> aDevice;
    aDevice->SetOutputSizePixel(Size(1200, 1200));

    const std::vector<Point> aPoints{ Point(1000, 1000), Point(5000, 1000),
                                      Point(5000, 4000), Point(1000, 4000) };
    tools::Polygon aPolygon(sal_uInt16(aPoints.size()), aPoints.data());
    tools::PolyPolygon aPolyPolygon(aPolygon);

    GDIMetaFile aPage;
    aPage.Record(aDevice.get());
    aDevice->Push();
    aDevice->SetMapMode(MapMode(MapUnit::Map100thMM));
    aDevice->DrawHatch(aPolyPolygon,
                       Hatch(HatchStyle::Single, ::Color(0x00, 0x00, 0x00), 200, Degree10(450)));
    aDevice->Pop();
    aPage.Stop();
    return aPage;
}

Bitmap maskBitmap()
{
    Bitmap aBitmap(Size(8, 4), vcl::PixelFormat::N32_BPP);
    BitmapScopedWriteAccess aAccess(aBitmap);
    for (sal_Int32 y = 0; y < 4; ++y)
        for (sal_Int32 x = 0; x < 8; ++x)
            aAccess->SetPixel(y, x, ::Color(0x00, 0x00, 0x00));
    return aBitmap;
}

GDIMetaFile scaledMaskPage()
{
    ScopedVclPtrInstance<VirtualDevice> aDevice;
    aDevice->SetOutputSizePixel(Size(1200, 1200));

    GDIMetaFile aPage;
    aPage.Record(aDevice.get());
    aDevice->Push();
    aDevice->SetMapMode(MapMode(MapUnit::Map100thMM));
    aDevice->DrawMask(Point(1000, 2000), Size(3000, 4000), maskBitmap(),
                      ::Color(0xff, 0x00, 0x00));
    aDevice->Pop();
    aPage.Stop();
    return aPage;
}

GDIMetaFile scaledMaskPartPage()
{
    ScopedVclPtrInstance<VirtualDevice> aDevice;
    aDevice->SetOutputSizePixel(Size(1200, 1200));

    GDIMetaFile aPage;
    aPage.Record(aDevice.get());
    aDevice->Push();
    aDevice->SetMapMode(MapMode(MapUnit::Map100thMM));
    aDevice->DrawMask(Point(1000, 2000), Size(3000, 4000), Point(0, 0), Size(8, 4),
                      maskBitmap(), ::Color(0xff, 0x00, 0x00), MetaActionType::MASKSCALEPART);
    aDevice->Pop();
    aPage.Stop();
    return aPage;
}

/** A page whose only content is a rectangular gradient inside a float
    transparent group with a uniform 50 % mask. */
GDIMetaFile gradientInGroupPage()
{
    const tools::Rectangle aGroup(Point(2000, 3000), Size(4000, 5000));
    GDIMetaFile aContent;
    aContent.SetPrefMapMode(
        MapMode(MapUnit::Map100thMM, aGroup.TopLeft(), Fraction(1), Fraction(1)));
    aContent.SetPrefSize(aGroup.GetSize());
    aContent.AddAction(
        new MetaGradientAction(tools::Rectangle(Point(2000, 3000), Size(2000, 1000)),
                               linearGradient()));

    Gradient aMask(css::awt::GradientStyle::GradientStyle_LINEAR, ::Color(128, 128, 128),
                   ::Color(128, 128, 128));
    aMask.SetSteps(2);

    GDIMetaFile aPage;
    aPage.SetPrefMapMode(MapMode(MapUnit::Map100thMM));
    aPage.SetPrefSize(Size(21000, 29700));
    aPage.AddAction(
        new MetaFloatTransparentAction(aContent, aGroup.TopLeft(), aGroup.GetSize(), aMask));
    return aPage;
}

/// Gradients OFD cannot express as a shading keep the raster fallback.
class RasterFallbackTest : public test::BootstrapFixture
{
public:
    void testHatchUsesPolygonBounds();
    void testMaskScaleUsesActionRectangle();
    void testMaskScalePartUsesDestinationRectangle();
    void testSteppedGradientStaysRaster();
    void testRectangularStyleGradientStaysRaster();
    void testEllipticalGradientStaysRaster();
    void testSteppedPolygonGradientStaysRaster();
    void testRectangularStylePolygonGradientStaysRaster();

    CPPUNIT_TEST_SUITE(RasterFallbackTest);
    CPPUNIT_TEST(testHatchUsesPolygonBounds);
    CPPUNIT_TEST(testMaskScaleUsesActionRectangle);
    CPPUNIT_TEST(testMaskScalePartUsesDestinationRectangle);
    CPPUNIT_TEST(testSteppedGradientStaysRaster);
    CPPUNIT_TEST(testRectangularStyleGradientStaysRaster);
    CPPUNIT_TEST(testEllipticalGradientStaysRaster);
    CPPUNIT_TEST(testSteppedPolygonGradientStaysRaster);
    CPPUNIT_TEST(testRectangularStylePolygonGradientStaysRaster);
    CPPUNIT_TEST_SUITE_END();
};

void RasterFallbackTest::testHatchUsesPolygonBounds()
{
    const std::string aPackage = exportPackage(hatchPage());
    CPPUNIT_ASSERT(!aPackage.empty());
    const std::string aPage = ofdtest::readPage(aPackage, 0);
    CPPUNIT_ASSERT(!aPage.empty());

    const std::vector<Boundary> aBoundaries = imageBoundaries(aPage);
    CPPUNIT_ASSERT_EQUAL(size_t(1), aBoundaries.size());
    // The hatch is bounded by its polygon (10,10)..(50,40) mm.
    CPPUNIT_ASSERT_DOUBLES_EQUAL(10.0, aBoundaries[0].x, 0.02);
    CPPUNIT_ASSERT_DOUBLES_EQUAL(10.0, aBoundaries[0].y, 0.02);
    CPPUNIT_ASSERT_DOUBLES_EQUAL(40.0, aBoundaries[0].width, 0.02);
    CPPUNIT_ASSERT_DOUBLES_EQUAL(30.0, aBoundaries[0].height, 0.02);
}

void RasterFallbackTest::testMaskScaleUsesActionRectangle()
{
    const std::string aPackage = exportPackage(scaledMaskPage());
    CPPUNIT_ASSERT(!aPackage.empty());
    const std::string aPage = ofdtest::readPage(aPackage, 0);
    CPPUNIT_ASSERT(!aPage.empty());

    const std::vector<Boundary> aBoundaries = imageBoundaries(aPage);
    CPPUNIT_ASSERT_EQUAL(size_t(1), aBoundaries.size());
    // The destination rectangle (10,20)..(40,60) mm.
    CPPUNIT_ASSERT_DOUBLES_EQUAL(10.0, aBoundaries[0].x, 0.02);
    CPPUNIT_ASSERT_DOUBLES_EQUAL(20.0, aBoundaries[0].y, 0.02);
    CPPUNIT_ASSERT_DOUBLES_EQUAL(30.0, aBoundaries[0].width, 0.02);
    CPPUNIT_ASSERT_DOUBLES_EQUAL(40.0, aBoundaries[0].height, 0.02);
}

void RasterFallbackTest::testMaskScalePartUsesDestinationRectangle()
{
    const std::string aPackage = exportPackage(scaledMaskPartPage());
    CPPUNIT_ASSERT(!aPackage.empty());
    const std::string aPage = ofdtest::readPage(aPackage, 0);
    CPPUNIT_ASSERT(!aPage.empty());

    const std::vector<Boundary> aBoundaries = imageBoundaries(aPage);
    CPPUNIT_ASSERT_EQUAL(size_t(1), aBoundaries.size());
    // The destination rectangle, not the source pixels.
    CPPUNIT_ASSERT_DOUBLES_EQUAL(10.0, aBoundaries[0].x, 0.02);
    CPPUNIT_ASSERT_DOUBLES_EQUAL(20.0, aBoundaries[0].y, 0.02);
    CPPUNIT_ASSERT_DOUBLES_EQUAL(30.0, aBoundaries[0].width, 0.02);
    CPPUNIT_ASSERT_DOUBLES_EQUAL(40.0, aBoundaries[0].height, 0.02);
}

void RasterFallbackTest::testSteppedGradientStaysRaster()
{
    // GetSteps() > 0 records discrete colour bands; a shading would replace
    // them with a continuous ramp.
    Gradient aGradient = linearGradient();
    aGradient.SetSteps(8);
    const std::string aPackage
        = exportPackage(gradientPage(tools::Rectangle(1000, 1000, 3000, 2000), aGradient));
    CPPUNIT_ASSERT(!aPackage.empty());
    const std::string aPage = ofdtest::readPage(aPackage, 0);
    CPPUNIT_ASSERT(!aPage.empty());

    const std::vector<Boundary> aBoundaries = imageBoundaries(aPage);
    CPPUNIT_ASSERT_EQUAL(size_t(1), aBoundaries.size());
    CPPUNIT_ASSERT_DOUBLES_EQUAL(10.0, aBoundaries[0].x, 0.02);
    CPPUNIT_ASSERT_DOUBLES_EQUAL(10.0, aBoundaries[0].y, 0.02);
    CPPUNIT_ASSERT_DOUBLES_EQUAL(20.0, aBoundaries[0].width, 0.02);
    CPPUNIT_ASSERT_DOUBLES_EQUAL(10.0, aBoundaries[0].height, 0.02);
    CPPUNIT_ASSERT(aPage.find("<ofd:AxialShd") == std::string::npos);
}

void RasterFallbackTest::testRectangularStyleGradientStaysRaster()
{
    // OFD has no rectangular shading.
    const std::string aPackage = exportPackage(
        gradientPage(tools::Rectangle(1000, 1000, 3000, 2000),
                     styleGradient(css::awt::GradientStyle::GradientStyle_RECT)));
    CPPUNIT_ASSERT(!aPackage.empty());
    const std::string aPage = ofdtest::readPage(aPackage, 0);
    CPPUNIT_ASSERT(!aPage.empty());

    CPPUNIT_ASSERT_EQUAL(size_t(1), imageBoundaries(aPage).size());
    CPPUNIT_ASSERT(aPage.find("<ofd:AxialShd") == std::string::npos);
    CPPUNIT_ASSERT(aPage.find("<ofd:RadialShd") == std::string::npos);
}

void RasterFallbackTest::testEllipticalGradientStaysRaster()
{
    const std::string aPackage = exportPackage(
        gradientPage(tools::Rectangle(1000, 1000, 3000, 2000),
                     styleGradient(css::awt::GradientStyle::GradientStyle_ELLIPTICAL)));
    CPPUNIT_ASSERT(!aPackage.empty());
    const std::string aPage = ofdtest::readPage(aPackage, 0);
    CPPUNIT_ASSERT(!aPage.empty());

    CPPUNIT_ASSERT_EQUAL(size_t(1), imageBoundaries(aPage).size());
    CPPUNIT_ASSERT(aPage.find("<ofd:RadialShd") == std::string::npos);
}

void RasterFallbackTest::testSteppedPolygonGradientStaysRaster()
{
    // GetSteps() > 0 records discrete colour bands, which a continuous shading
    // would flatten; a polygon gradient keeps the raster fallback then.
    Gradient aGradient = linearGradient();
    aGradient.SetSteps(8);
    const std::string aPackage = exportPackage(gradientExPage(trianglePolygon(), aGradient));
    CPPUNIT_ASSERT(!aPackage.empty());
    const std::string aPage = ofdtest::readPage(aPackage, 0);
    CPPUNIT_ASSERT(!aPage.empty());

    // The fallback replays the polygon (and, as VCL records it, the bounding
    // box the same shading is painted on) into an image.
    const std::vector<Boundary> aBoundaries = imageBoundaries(aPage);
    CPPUNIT_ASSERT(!aBoundaries.empty());
    CPPUNIT_ASSERT_DOUBLES_EQUAL(10.0, aBoundaries[0].x, 0.02);
    CPPUNIT_ASSERT_DOUBLES_EQUAL(10.0, aBoundaries[0].y, 0.02);
    CPPUNIT_ASSERT_DOUBLES_EQUAL(40.0, aBoundaries[0].width, 0.02);
    CPPUNIT_ASSERT_DOUBLES_EQUAL(30.0, aBoundaries[0].height, 0.02);
    CPPUNIT_ASSERT(aPage.find("<ofd:AxialShd") == std::string::npos);
}

void RasterFallbackTest::testRectangularStylePolygonGradientStaysRaster()
{
    // OFD has no rectangular or elliptical shading for a polygon either.
    for (const auto eStyle : { css::awt::GradientStyle::GradientStyle_RECT,
                               css::awt::GradientStyle::GradientStyle_ELLIPTICAL,
                               css::awt::GradientStyle::GradientStyle_SQUARE })
    {
        const std::string aPackage
            = exportPackage(gradientExPage(trianglePolygon(), styleGradient(eStyle)));
        CPPUNIT_ASSERT(!aPackage.empty());
        const std::string aPage = ofdtest::readPage(aPackage, 0);
        CPPUNIT_ASSERT(!aPage.empty());

        CPPUNIT_ASSERT(!imageBoundaries(aPage).empty());
        CPPUNIT_ASSERT(aPage.find("<ofd:AxialShd") == std::string::npos);
        CPPUNIT_ASSERT(aPage.find("<ofd:RadialShd") == std::string::npos);
    }
}

/** Continuous rectangular gradients are a path filled with an OFD shading. */
class VectorGradientTest : public test::BootstrapFixture
{
public:
    void testLinearGradientDirections();
    void testAxialGradientIsMirrored();
    void testRadialGradientSpansTheDiagonal();
    void testRadialGradientFollowsOffset();
    void testBorderBecomesAStopOffset();
    void testIntensityScalesTheStopColours();
    void testMapModeOriginMovesTheShading();
    void testClipKeepsTheShadedArea();
    void testGradientOutsideTheClipIsDropped();
    void testGradientInsideATransparentGroup();

    CPPUNIT_TEST_SUITE(VectorGradientTest);
    CPPUNIT_TEST(testLinearGradientDirections);
    CPPUNIT_TEST(testAxialGradientIsMirrored);
    CPPUNIT_TEST(testRadialGradientSpansTheDiagonal);
    CPPUNIT_TEST(testRadialGradientFollowsOffset);
    CPPUNIT_TEST(testBorderBecomesAStopOffset);
    CPPUNIT_TEST(testIntensityScalesTheStopColours);
    CPPUNIT_TEST(testMapModeOriginMovesTheShading);
    CPPUNIT_TEST(testClipKeepsTheShadedArea);
    CPPUNIT_TEST(testGradientOutsideTheClipIsDropped);
    CPPUNIT_TEST(testGradientInsideATransparentGroup);
    CPPUNIT_TEST_SUITE_END();

private:
    static std::string exportShadedPage(const tools::Rectangle& rRect, const Gradient& rGradient,
                                        const Point& rOrigin = Point(),
                                        const tools::Rectangle* pClip = nullptr);
};

std::string VectorGradientTest::exportShadedPage(const tools::Rectangle& rRect,
                                                 const Gradient& rGradient, const Point& rOrigin,
                                                 const tools::Rectangle* pClip)
{
    const std::string aPackage = exportPackage(gradientPage(rRect, rGradient, rOrigin, pClip));
    CPPUNIT_ASSERT(!aPackage.empty());
    const std::string aPage = ofdtest::readPage(aPackage, 0);
    CPPUNIT_ASSERT(!aPage.empty());
    return aPage;
}

void VectorGradientTest::testLinearGradientDirections()
{
    // The gradient fills (10,10)..(30,20) mm; VCL runs a LINEAR gradient from
    // the top to the bottom of its rectangle and turns that axis by the angle,
    // counter clockwise in the Y down page coordinate system.
    const tools::Rectangle aRect(1000, 1000, 3000, 2000);
    struct
    {
        Degree10 angle;
        double startX;
        double startY;
        double endX;
        double endY;
    } const aCases[] = {
        { Degree10(0), 10.0, 0.0, 10.0, 10.0 }, // top to bottom
        { Degree10(900), 0.0, 5.0, 20.0, 5.0 }, // left to right
        { Degree10(1800), 10.0, 10.0, 10.0, 0.0 }, // bottom to top
        { Degree10(2700), 20.0, 5.0, 0.0, 5.0 }, // right to left
    };

    for (const auto& rCase : aCases)
    {
        const std::string aPage = exportShadedPage(aRect, linearGradient(rCase.angle));

        // The gradient is a fill of a path, not an image any more.
        CPPUNIT_ASSERT_EQUAL(size_t(0), imageBoundaries(aPage).size());
        CPPUNIT_ASSERT_EQUAL(size_t(1), countOf(aPage, "<ofd:PathObject"));
        CPPUNIT_ASSERT(aPage.find("Fill=\"true\"") != std::string::npos);
        CPPUNIT_ASSERT(aPage.find("Stroke=\"false\"") != std::string::npos);
        // The shading is the fill colour of the path and carries the ofd prefix
        // once: a doubled element prefix is not valid XML.
        CPPUNIT_ASSERT(aPage.find("<ofd:FillColor><ofd:AxialShd") != std::string::npos);
        CPPUNIT_ASSERT(aPage.find("<ofd:<ofd:") == std::string::npos);

        const Boundary aBoundary = pathBoundary(aPage);
        CPPUNIT_ASSERT_DOUBLES_EQUAL(10.0, aBoundary.x, 0.02);
        CPPUNIT_ASSERT_DOUBLES_EQUAL(10.0, aBoundary.y, 0.02);
        CPPUNIT_ASSERT_DOUBLES_EQUAL(20.0, aBoundary.width, 0.02);
        CPPUNIT_ASSERT_DOUBLES_EQUAL(10.0, aBoundary.height, 0.02);

        const Shading aShading = parseShading(aPage);
        CPPUNIT_ASSERT(aShading.found);
        CPPUNIT_ASSERT(!aShading.radial);
        CPPUNIT_ASSERT_EQUAL(size_t(2), aShading.start.size());
        CPPUNIT_ASSERT_EQUAL(size_t(2), aShading.end.size());
        CPPUNIT_ASSERT_DOUBLES_EQUAL(rCase.startX, aShading.start[0], 0.02);
        CPPUNIT_ASSERT_DOUBLES_EQUAL(rCase.startY, aShading.start[1], 0.02);
        CPPUNIT_ASSERT_DOUBLES_EQUAL(rCase.endX, aShading.end[0], 0.02);
        CPPUNIT_ASSERT_DOUBLES_EQUAL(rCase.endY, aShading.end[1], 0.02);

        // Start colour at the start point, end colour at the end point.
        CPPUNIT_ASSERT_EQUAL(size_t(2), aShading.offsets.size());
        CPPUNIT_ASSERT_DOUBLES_EQUAL(0.0, aShading.offsets[0], 0.001);
        CPPUNIT_ASSERT_DOUBLES_EQUAL(1.0, aShading.offsets[1], 0.001);
        CPPUNIT_ASSERT_EQUAL(size_t(3), aShading.colors[0].size());
        CPPUNIT_ASSERT_DOUBLES_EQUAL(255.0, aShading.colors[0][0], 0.01);
        CPPUNIT_ASSERT_DOUBLES_EQUAL(0.0, aShading.colors[0][2], 0.01);
        CPPUNIT_ASSERT_DOUBLES_EQUAL(0.0, aShading.colors[1][0], 0.01);
        CPPUNIT_ASSERT_DOUBLES_EQUAL(255.0, aShading.colors[1][2], 0.01);
    }
}

void VectorGradientTest::testAxialGradientIsMirrored()
{
    // VCL mirrors an AXIAL gradient: the end colour is on both ends and the
    // start colour in the middle of the same axis.
    const std::string aPage
        = exportShadedPage(tools::Rectangle(1000, 1000, 3000, 2000),
                           styleGradient(css::awt::GradientStyle::GradientStyle_AXIAL));

    CPPUNIT_ASSERT_EQUAL(size_t(0), imageBoundaries(aPage).size());
    const Shading aShading = parseShading(aPage);
    CPPUNIT_ASSERT(aShading.found);
    CPPUNIT_ASSERT(!aShading.radial);
    CPPUNIT_ASSERT_DOUBLES_EQUAL(10.0, aShading.start[0], 0.02);
    CPPUNIT_ASSERT_DOUBLES_EQUAL(0.0, aShading.start[1], 0.02);
    CPPUNIT_ASSERT_DOUBLES_EQUAL(10.0, aShading.end[0], 0.02);
    CPPUNIT_ASSERT_DOUBLES_EQUAL(10.0, aShading.end[1], 0.02);

    CPPUNIT_ASSERT_EQUAL(size_t(3), aShading.offsets.size());
    CPPUNIT_ASSERT_DOUBLES_EQUAL(0.0, aShading.offsets[0], 0.001);
    CPPUNIT_ASSERT_DOUBLES_EQUAL(0.5, aShading.offsets[1], 0.001);
    CPPUNIT_ASSERT_DOUBLES_EQUAL(1.0, aShading.offsets[2], 0.001);
    // End colour (blue) at both ends, start colour (red) in the middle.
    CPPUNIT_ASSERT_DOUBLES_EQUAL(255.0, aShading.colors[0][2], 0.01);
    CPPUNIT_ASSERT_DOUBLES_EQUAL(0.0, aShading.colors[0][0], 0.01);
    CPPUNIT_ASSERT_DOUBLES_EQUAL(255.0, aShading.colors[1][0], 0.01);
    CPPUNIT_ASSERT_DOUBLES_EQUAL(0.0, aShading.colors[1][2], 0.01);
    CPPUNIT_ASSERT_DOUBLES_EQUAL(255.0, aShading.colors[2][2], 0.01);
    CPPUNIT_ASSERT_DOUBLES_EQUAL(0.0, aShading.colors[2][0], 0.01);
}

void VectorGradientTest::testRadialGradientSpansTheDiagonal()
{
    // A RADIAL gradient is a circle in the centre of the rectangle, its radius
    // is half the diagonal, the start colour is at the outer edge and the end
    // colour in the centre.
    const std::string aPage
        = exportShadedPage(tools::Rectangle(1000, 1000, 3000, 2000),
                           styleGradient(css::awt::GradientStyle::GradientStyle_RADIAL));

    CPPUNIT_ASSERT_EQUAL(size_t(0), imageBoundaries(aPage).size());
    const Shading aShading = parseShading(aPage);
    CPPUNIT_ASSERT(aShading.found);
    CPPUNIT_ASSERT(aShading.radial);
    // Centre of the rect: (20, 15) mm, which is (10, 5) mm local.
    CPPUNIT_ASSERT_DOUBLES_EQUAL(10.0, aShading.start[0], 0.02);
    CPPUNIT_ASSERT_DOUBLES_EQUAL(5.0, aShading.start[1], 0.02);
    CPPUNIT_ASSERT_DOUBLES_EQUAL(10.0, aShading.end[0], 0.02);
    CPPUNIT_ASSERT_DOUBLES_EQUAL(5.0, aShading.end[1], 0.02);
    CPPUNIT_ASSERT_DOUBLES_EQUAL(0.0, aShading.startRadius, 0.001);
    // hypot(20.01, 10.01) / 2 = 11.185 mm.
    CPPUNIT_ASSERT_DOUBLES_EQUAL(11.185, aShading.endRadius, 0.02);

    CPPUNIT_ASSERT_EQUAL(size_t(2), aShading.offsets.size());
    // End colour in the centre, start colour at the outer edge.
    CPPUNIT_ASSERT_DOUBLES_EQUAL(0.0, aShading.offsets[0], 0.001);
    CPPUNIT_ASSERT_DOUBLES_EQUAL(1.0, aShading.offsets[1], 0.001);
    CPPUNIT_ASSERT_DOUBLES_EQUAL(255.0, aShading.colors[0][2], 0.01);
    CPPUNIT_ASSERT_DOUBLES_EQUAL(255.0, aShading.colors[1][0], 0.01);
}

void VectorGradientTest::testRadialGradientFollowsOffset()
{
    // OfsX/OfsY move the centre of a radial gradient inside the rectangle.
    Gradient aGradient = styleGradient(css::awt::GradientStyle::GradientStyle_RADIAL);
    aGradient.SetOfsX(25);
    aGradient.SetOfsY(75);
    const std::string aPage
        = exportShadedPage(tools::Rectangle(1000, 1000, 3000, 2000), aGradient);

    const Shading aShading = parseShading(aPage);
    CPPUNIT_ASSERT(aShading.radial);
    // (1000 + 2001 * 25 / 100) / 100 = 15 mm, (1000 + 1001 * 75 / 100) / 100 = 17.5 mm.
    CPPUNIT_ASSERT_DOUBLES_EQUAL(5.0, aShading.start[0], 0.02);
    CPPUNIT_ASSERT_DOUBLES_EQUAL(7.5, aShading.start[1], 0.02);
}

void VectorGradientTest::testBorderBecomesAStopOffset()
{
    // Border keeps the outer band in the colour of that end; the band is
    // Border/100 of the gradient axis for LINEAR and Border/200 for AXIAL.
    Gradient aLinear = linearGradient();
    aLinear.SetBorder(25);
    const Shading aLinearShading
        = parseShading(exportShadedPage(tools::Rectangle(1000, 1000, 3000, 2000), aLinear));
    CPPUNIT_ASSERT_EQUAL(size_t(2), aLinearShading.offsets.size());
    CPPUNIT_ASSERT_DOUBLES_EQUAL(0.25, aLinearShading.offsets[0], 0.01);
    CPPUNIT_ASSERT_DOUBLES_EQUAL(1.0, aLinearShading.offsets[1], 0.01);
    // The band carries the start colour.
    CPPUNIT_ASSERT_DOUBLES_EQUAL(255.0, aLinearShading.colors[0][0], 0.01);

    Gradient aAxial = styleGradient(css::awt::GradientStyle::GradientStyle_AXIAL);
    aAxial.SetBorder(50);
    const Shading aAxialShading
        = parseShading(exportShadedPage(tools::Rectangle(1000, 1000, 3000, 2000), aAxial));
    CPPUNIT_ASSERT_EQUAL(size_t(3), aAxialShading.offsets.size());
    CPPUNIT_ASSERT_DOUBLES_EQUAL(0.25, aAxialShading.offsets[0], 0.01);
    CPPUNIT_ASSERT_DOUBLES_EQUAL(0.5, aAxialShading.offsets[1], 0.01);
    CPPUNIT_ASSERT_DOUBLES_EQUAL(0.75, aAxialShading.offsets[2], 0.01);
    // Both ends keep the end colour of the mirrored gradient.
    CPPUNIT_ASSERT_DOUBLES_EQUAL(255.0, aAxialShading.colors[0][2], 0.01);
    CPPUNIT_ASSERT_DOUBLES_EQUAL(255.0, aAxialShading.colors[2][2], 0.01);
    CPPUNIT_ASSERT_DOUBLES_EQUAL(255.0, aAxialShading.colors[1][0], 0.01);
}

void VectorGradientTest::testIntensityScalesTheStopColours()
{
    // VCL scales the channels of the stop colours with the intensity, with an
    // integer division: 255 * 50 / 100 = 127 and 255 * 40 / 100 = 102.
    Gradient aGradient = linearGradient();
    aGradient.SetStartIntensity(50);
    aGradient.SetEndIntensity(40);
    const Shading aShading
        = parseShading(exportShadedPage(tools::Rectangle(1000, 1000, 3000, 2000), aGradient));

    CPPUNIT_ASSERT_EQUAL(size_t(2), aShading.colors.size());
    CPPUNIT_ASSERT_DOUBLES_EQUAL(127.0, aShading.colors[0][0], 0.01);
    CPPUNIT_ASSERT_DOUBLES_EQUAL(0.0, aShading.colors[0][1], 0.01);
    CPPUNIT_ASSERT_DOUBLES_EQUAL(102.0, aShading.colors[1][2], 0.01);
}

void VectorGradientTest::testMapModeOriginMovesTheShading()
{
    // A chart records its contents in a map mode translated to the position of
    // the chart.  The object moves with that origin, the shading stays local to
    // the object.
    const std::string aPage
        = exportShadedPage(tools::Rectangle(1000, 1000, 3000, 2000), linearGradient(),
                           Point(2000, 3000));

    const Boundary aBoundary = pathBoundary(aPage);
    CPPUNIT_ASSERT_DOUBLES_EQUAL(30.0, aBoundary.x, 0.02);
    CPPUNIT_ASSERT_DOUBLES_EQUAL(40.0, aBoundary.y, 0.02);
    CPPUNIT_ASSERT_DOUBLES_EQUAL(20.0, aBoundary.width, 0.02);
    CPPUNIT_ASSERT_DOUBLES_EQUAL(10.0, aBoundary.height, 0.02);

    const Shading aShading = parseShading(aPage);
    CPPUNIT_ASSERT_DOUBLES_EQUAL(10.0, aShading.start[0], 0.02);
    CPPUNIT_ASSERT_DOUBLES_EQUAL(0.0, aShading.start[1], 0.02);
    CPPUNIT_ASSERT_DOUBLES_EQUAL(10.0, aShading.end[0], 0.02);
    CPPUNIT_ASSERT_DOUBLES_EQUAL(10.0, aShading.end[1], 0.02);
}

void VectorGradientTest::testClipKeepsTheShadedArea()
{
    // The clip limits the painted area but is not the filled shape: the path
    // keeps the rectangle of the action and the clip is written next to it, so
    // that the shading keeps its position inside the rectangle.
    const std::string aPage
        = exportShadedPage(tools::Rectangle(2000, 1500, 5000, 3500), linearGradient(), Point(),
                           new tools::Rectangle(1000, 1000, 3000, 2000));

    CPPUNIT_ASSERT_EQUAL(size_t(0), imageBoundaries(aPage).size());
    const Boundary aBoundary = pathBoundary(aPage);
    CPPUNIT_ASSERT_DOUBLES_EQUAL(20.0, aBoundary.x, 0.02);
    CPPUNIT_ASSERT_DOUBLES_EQUAL(15.0, aBoundary.y, 0.02);
    CPPUNIT_ASSERT_DOUBLES_EQUAL(30.0, aBoundary.width, 0.02);
    CPPUNIT_ASSERT_DOUBLES_EQUAL(20.0, aBoundary.height, 0.02);
    CPPUNIT_ASSERT(aPage.find("<ofd:Clips>") != std::string::npos);

    // The axis belongs to the whole rectangle, not to the visible part.
    const Shading aShading = parseShading(aPage);
    CPPUNIT_ASSERT_DOUBLES_EQUAL(15.0, aShading.start[0], 0.02);
    CPPUNIT_ASSERT_DOUBLES_EQUAL(0.0, aShading.start[1], 0.02);
    CPPUNIT_ASSERT_DOUBLES_EQUAL(15.0, aShading.end[0], 0.02);
    CPPUNIT_ASSERT_DOUBLES_EQUAL(20.0, aShading.end[1], 0.02);
}

void VectorGradientTest::testGradientOutsideTheClipIsDropped()
{
    // A gradient that is completely clipped paints nothing: no image, no path,
    // and the reason is reported.
    std::vector<filter::ofd::Package::Warning> aWarnings;
    const std::string aPackage = exportPackage(
        gradientPage(tools::Rectangle(4000, 4000, 6000, 5000), linearGradient(), Point(),
                     new tools::Rectangle(1000, 1000, 3000, 2000)),
        &aWarnings);
    CPPUNIT_ASSERT(!aPackage.empty());
    const std::string aPage = ofdtest::readPage(aPackage, 0);
    CPPUNIT_ASSERT(!aPage.empty());

    CPPUNIT_ASSERT_EQUAL(size_t(0), imageBoundaries(aPage).size());
    CPPUNIT_ASSERT_EQUAL(size_t(0), countOf(aPage, "<ofd:PathObject"));
    CPPUNIT_ASSERT_EQUAL(size_t(1), aWarnings.size());
    CPPUNIT_ASSERT_EQUAL(u"gradient-fill"_ustr, aWarnings[0].kind);
}

void VectorGradientTest::testGradientInsideATransparentGroup()
{
    // A gradient of a transparency group keeps the group alpha and stays a
    // vector object.
    std::vector<filter::ofd::Package::Warning> aWarnings;
    const std::string aPackage = exportPackage(gradientInGroupPage(), &aWarnings);
    CPPUNIT_ASSERT(!aPackage.empty());
    const std::string aPage = ofdtest::readPage(aPackage, 0);
    CPPUNIT_ASSERT(!aPage.empty());

    CPPUNIT_ASSERT_EQUAL(size_t(0), imageBoundaries(aPage).size());
    CPPUNIT_ASSERT_EQUAL(size_t(1), countOf(aPage, "<ofd:PathObject"));
    // The mask grey level 128 is a 50 % transparency.
    CPPUNIT_ASSERT(aPage.find("Alpha=\"127\"") != std::string::npos);
    const Shading aShading = parseShading(aPage);
    CPPUNIT_ASSERT(aShading.found);
    CPPUNIT_ASSERT(aWarnings.empty());
}

/** Continuous gradients of a polygon are a path of that polygon filled with an
    OFD shading. */
class VectorGradientExTest : public test::BootstrapFixture
{
public:
    void testTriangleKeepsItsGeometry();
    void testStarKeepsAllVertices();
    void testPolygonWithHoleKeepsEvenOdd();
    void testAxialGradientOfAPolygon();
    void testRadialGradientOfAPolygon();
    void testPolygonGradientIsNotDuplicated();
    void testStateClipDoesNotCutThePolygon();
    void testMapModeOriginMovesThePolygon();
    void testGradientInsideATransparentGroup();

    CPPUNIT_TEST_SUITE(VectorGradientExTest);
    CPPUNIT_TEST(testTriangleKeepsItsGeometry);
    CPPUNIT_TEST(testStarKeepsAllVertices);
    CPPUNIT_TEST(testPolygonWithHoleKeepsEvenOdd);
    CPPUNIT_TEST(testAxialGradientOfAPolygon);
    CPPUNIT_TEST(testRadialGradientOfAPolygon);
    CPPUNIT_TEST(testPolygonGradientIsNotDuplicated);
    CPPUNIT_TEST(testStateClipDoesNotCutThePolygon);
    CPPUNIT_TEST(testMapModeOriginMovesThePolygon);
    CPPUNIT_TEST(testGradientInsideATransparentGroup);
    CPPUNIT_TEST_SUITE_END();

private:
    static std::string
    exportGradientExPage(const tools::PolyPolygon& rPolyPoly, const Gradient& rGradient,
                         const Point& rOrigin = Point(),
                         const tools::Rectangle* pClip = nullptr,
                         std::vector<filter::ofd::Package::Warning>* pWarnings = nullptr);
};

std::string VectorGradientExTest::exportGradientExPage(
    const tools::PolyPolygon& rPolyPoly, const Gradient& rGradient, const Point& rOrigin,
    const tools::Rectangle* pClip, std::vector<filter::ofd::Package::Warning>* pWarnings)
{
    const std::string aPackage
        = exportPackage(gradientExPage(rPolyPoly, rGradient, rOrigin, pClip), pWarnings);
    CPPUNIT_ASSERT(!aPackage.empty());
    const std::string aPage = ofdtest::readPage(aPackage, 0);
    CPPUNIT_ASSERT(!aPage.empty());
    return aPage;
}

void VectorGradientExTest::testTriangleKeepsItsGeometry()
{
    // The gradient fills the triangle (10,10) (50,10) (30,40) mm, whose
    // bounding box is (10,10)..(50,40) mm and therefore the object boundary.
    const std::string aPage = exportGradientExPage(trianglePolygon(), linearGradient());

    CPPUNIT_ASSERT_EQUAL(size_t(0), imageBoundaries(aPage).size());
    CPPUNIT_ASSERT_EQUAL(size_t(1), countOf(aPage, "<ofd:PathObject"));
    CPPUNIT_ASSERT(aPage.find("Fill=\"true\"") != std::string::npos);
    CPPUNIT_ASSERT(aPage.find("Stroke=\"false\"") != std::string::npos);
    // A poly-polygon is filled through its region, which is even-odd.
    CPPUNIT_ASSERT(aPage.find("Rule=\"Even-Odd\"") != std::string::npos);

    const Boundary aBoundary = pathBoundary(aPage);
    CPPUNIT_ASSERT_DOUBLES_EQUAL(10.0, aBoundary.x, 0.02);
    CPPUNIT_ASSERT_DOUBLES_EQUAL(10.0, aBoundary.y, 0.02);
    CPPUNIT_ASSERT_DOUBLES_EQUAL(40.0, aBoundary.width, 0.02);
    CPPUNIT_ASSERT_DOUBLES_EQUAL(30.0, aBoundary.height, 0.02);

    // The geometry is the triangle in the local coordinates of the boundary:
    // three corners and the closing edge.
    const std::string aData = abbreviatedData(aPage);
    CPPUNIT_ASSERT(aData.find("M 0 0") != std::string::npos);
    CPPUNIT_ASSERT(aData.find("L 40 0") != std::string::npos);
    CPPUNIT_ASSERT(aData.find("L 20 30") != std::string::npos);
    CPPUNIT_ASSERT(aData.find("L 0 0 C") != std::string::npos);

    // VCL paints the shading on the bounding box of the polygon: the axis runs
    // from the middle of its top edge to the middle of its bottom edge, here in
    // local coordinates.
    const Shading aShading = parseShading(aPage);
    CPPUNIT_ASSERT(aShading.found);
    CPPUNIT_ASSERT(!aShading.radial);
    CPPUNIT_ASSERT_DOUBLES_EQUAL(20.0, aShading.start[0], 0.02);
    CPPUNIT_ASSERT_DOUBLES_EQUAL(0.0, aShading.start[1], 0.02);
    CPPUNIT_ASSERT_DOUBLES_EQUAL(20.0, aShading.end[0], 0.02);
    CPPUNIT_ASSERT_DOUBLES_EQUAL(30.0, aShading.end[1], 0.02);
}

void VectorGradientExTest::testStarKeepsAllVertices()
{
    // A five pointed star is one sub-path; none of its ten corners may be lost.
    const std::string aPage = exportGradientExPage(starPolygon(), linearGradient());

    CPPUNIT_ASSERT_EQUAL(size_t(0), imageBoundaries(aPage).size());
    CPPUNIT_ASSERT_EQUAL(size_t(1), countOf(aPage, "<ofd:PathObject"));
    CPPUNIT_ASSERT(aPage.find("Rule=\"Even-Odd\"") != std::string::npos);

    // One move, nine edges to the remaining corners and the closing edge.
    const std::string aData = abbreviatedData(aPage);
    CPPUNIT_ASSERT_EQUAL(size_t(1), countOf(aData, "M "));
    CPPUNIT_ASSERT_EQUAL(size_t(10), countOf(aData, "L "));
    CPPUNIT_ASSERT(aData.find(" C") != std::string::npos);

    // The boundary is the bounding box of the star: (10.98,5)..(49.02,41.18) mm
    // for the outer radius of 20 mm and the inner radius of 8 mm.
    const Boundary aBoundary = pathBoundary(aPage);
    CPPUNIT_ASSERT_DOUBLES_EQUAL(10.98, aBoundary.x, 0.02);
    CPPUNIT_ASSERT_DOUBLES_EQUAL(5.0, aBoundary.y, 0.02);
    CPPUNIT_ASSERT_DOUBLES_EQUAL(38.04, aBoundary.width, 0.05);
    CPPUNIT_ASSERT_DOUBLES_EQUAL(36.18, aBoundary.height, 0.05);
}

void VectorGradientExTest::testPolygonWithHoleKeepsEvenOdd()
{
    // A square with a square hole keeps both sub-paths and the even-odd rule,
    // so that the inner ring stays transparent.
    const std::string aPage = exportGradientExPage(polygonWithHole(), linearGradient());

    CPPUNIT_ASSERT_EQUAL(size_t(0), imageBoundaries(aPage).size());
    CPPUNIT_ASSERT_EQUAL(size_t(1), countOf(aPage, "<ofd:PathObject"));
    CPPUNIT_ASSERT(aPage.find("Rule=\"Even-Odd\"") != std::string::npos);

    const Boundary aBoundary = pathBoundary(aPage);
    CPPUNIT_ASSERT_DOUBLES_EQUAL(10.0, aBoundary.x, 0.02);
    CPPUNIT_ASSERT_DOUBLES_EQUAL(10.0, aBoundary.y, 0.02);
    CPPUNIT_ASSERT_DOUBLES_EQUAL(40.0, aBoundary.width, 0.02);
    CPPUNIT_ASSERT_DOUBLES_EQUAL(30.0, aBoundary.height, 0.02);

    const std::string aData = abbreviatedData(aPage);
    // Two sub-paths: the outer square and the hole.
    CPPUNIT_ASSERT_EQUAL(size_t(2), countOf(aData, "M "));
    CPPUNIT_ASSERT(aData.find("M 0 0") != std::string::npos);
    CPPUNIT_ASSERT(aData.find("M 10 10") != std::string::npos);
    CPPUNIT_ASSERT(aData.find("L 30 10") != std::string::npos);
    CPPUNIT_ASSERT(aData.find("L 30 20") != std::string::npos);
}

void VectorGradientExTest::testAxialGradientOfAPolygon()
{
    // An AXIAL gradient is mirrored like the rectangular one: three stops, the
    // end colour on both ends of the axis of the polygon's bounding box.
    const std::string aPage = exportGradientExPage(
        trianglePolygon(), styleGradient(css::awt::GradientStyle::GradientStyle_AXIAL));

    CPPUNIT_ASSERT_EQUAL(size_t(0), imageBoundaries(aPage).size());
    const Shading aShading = parseShading(aPage);
    CPPUNIT_ASSERT(aShading.found);
    CPPUNIT_ASSERT(!aShading.radial);
    CPPUNIT_ASSERT_EQUAL(size_t(3), aShading.offsets.size());
    CPPUNIT_ASSERT_DOUBLES_EQUAL(0.0, aShading.offsets[0], 0.001);
    CPPUNIT_ASSERT_DOUBLES_EQUAL(0.5, aShading.offsets[1], 0.001);
    CPPUNIT_ASSERT_DOUBLES_EQUAL(1.0, aShading.offsets[2], 0.001);
    // End colour (blue) at both ends, start colour (red) in the middle.
    CPPUNIT_ASSERT_DOUBLES_EQUAL(255.0, aShading.colors[0][2], 0.01);
    CPPUNIT_ASSERT_DOUBLES_EQUAL(0.0, aShading.colors[0][0], 0.01);
    CPPUNIT_ASSERT_DOUBLES_EQUAL(255.0, aShading.colors[1][0], 0.01);
    CPPUNIT_ASSERT_DOUBLES_EQUAL(255.0, aShading.colors[2][2], 0.01);
}

void VectorGradientExTest::testRadialGradientOfAPolygon()
{
    // A RADIAL gradient is a circle around the centre of the bounding box of
    // the polygon, its radius is half the diagonal of that box.
    const std::string aPage = exportGradientExPage(
        trianglePolygon(), styleGradient(css::awt::GradientStyle::GradientStyle_RADIAL));

    CPPUNIT_ASSERT_EQUAL(size_t(0), imageBoundaries(aPage).size());
    const Shading aShading = parseShading(aPage);
    CPPUNIT_ASSERT(aShading.found);
    CPPUNIT_ASSERT(aShading.radial);
    // The centre (30,25) mm is (20,15) mm in the local coordinates.
    CPPUNIT_ASSERT_DOUBLES_EQUAL(20.0, aShading.start[0], 0.02);
    CPPUNIT_ASSERT_DOUBLES_EQUAL(15.0, aShading.start[1], 0.02);
    CPPUNIT_ASSERT_DOUBLES_EQUAL(20.0, aShading.end[0], 0.02);
    CPPUNIT_ASSERT_DOUBLES_EQUAL(15.0, aShading.end[1], 0.02);
    CPPUNIT_ASSERT_DOUBLES_EQUAL(0.0, aShading.startRadius, 0.001);
    // hypot(40, 30) / 2 = 25 mm.
    CPPUNIT_ASSERT_DOUBLES_EQUAL(25.0, aShading.endRadius, 0.02);
    // End colour in the centre, start colour at the outer edge.
    CPPUNIT_ASSERT_DOUBLES_EQUAL(255.0, aShading.colors[0][2], 0.01);
    CPPUNIT_ASSERT_DOUBLES_EQUAL(255.0, aShading.colors[1][0], 0.01);
}

void VectorGradientExTest::testPolygonGradientIsNotDuplicated()
{
    // VCL records the gradient of a polygon twice: the GRADIENTEX action with
    // the polygon and, right behind it, the same shading painted on the
    // bounding box and clipped to the polygon.  The vector object carries both,
    // so the repeated sequence must not become a second object.
    const std::string aPage = exportGradientExPage(trianglePolygon(), linearGradient());

    CPPUNIT_ASSERT_EQUAL(size_t(0), imageBoundaries(aPage).size());
    CPPUNIT_ASSERT_EQUAL(size_t(1), countOf(aPage, "<ofd:PathObject"));
    CPPUNIT_ASSERT_EQUAL(size_t(1), countOf(aPage, "<ofd:AxialShd"));
    // The dropped rectangular gradient would have written the clip of the
    // polygon on a second object.
    CPPUNIT_ASSERT_EQUAL(size_t(0), countOf(aPage, "<ofd:Clips>"));
}

void VectorGradientExTest::testStateClipDoesNotCutThePolygon()
{
    // VCL records the shading of a polygon gradient twice: the GRADIENTEX action,
    // painted inside the clip of the recording, and the same shading on the
    // bounding box of the polygon with the clip replaced by the polygon
    // (OutputDevice::ClipAndDrawGradientMetafile()).  Both together paint the
    // whole polygon, so the vector object is the polygon without a clip - inside
    // and outside of the recorded clip alike.  Writing the clip would cut a chart
    // wall that reaches into the margin of the page, which the PDF reference
    // paints as well.
    const std::string aPage
        = exportGradientExPage(trianglePolygon(), linearGradient(), Point(),
                               new tools::Rectangle(1000, 1000, 2500, 2000));

    CPPUNIT_ASSERT_EQUAL(size_t(0), imageBoundaries(aPage).size());
    CPPUNIT_ASSERT_EQUAL(size_t(1), countOf(aPage, "<ofd:PathObject"));
    CPPUNIT_ASSERT(aPage.find("<ofd:Clips>") == std::string::npos);

    const Boundary aBoundary = pathBoundary(aPage);
    CPPUNIT_ASSERT_DOUBLES_EQUAL(10.0, aBoundary.x, 0.02);
    CPPUNIT_ASSERT_DOUBLES_EQUAL(10.0, aBoundary.y, 0.02);
    CPPUNIT_ASSERT_DOUBLES_EQUAL(40.0, aBoundary.width, 0.02);
    CPPUNIT_ASSERT_DOUBLES_EQUAL(30.0, aBoundary.height, 0.02);

    // The axis belongs to the whole polygon, not to the visible part.
    const Shading aShading = parseShading(aPage);
    CPPUNIT_ASSERT_DOUBLES_EQUAL(20.0, aShading.start[0], 0.02);
    CPPUNIT_ASSERT_DOUBLES_EQUAL(0.0, aShading.start[1], 0.02);
    CPPUNIT_ASSERT_DOUBLES_EQUAL(20.0, aShading.end[0], 0.02);
    CPPUNIT_ASSERT_DOUBLES_EQUAL(30.0, aShading.end[1], 0.02);

    // A polygon that the clip excludes completely is painted as well, for the
    // same reason, and nothing is reported as degraded.
    std::vector<filter::ofd::Package::Warning> aWarnings;
    const std::string aOutside
        = exportGradientExPage(polyPolygon({ { Point(4000, 4000), Point(6000, 4000),
                                               Point(5000, 5000) } }),
                               linearGradient(), Point(),
                               new tools::Rectangle(1000, 1000, 3000, 2000), &aWarnings);
    CPPUNIT_ASSERT_EQUAL(size_t(1), countOf(aOutside, "<ofd:PathObject"));
    CPPUNIT_ASSERT_EQUAL(size_t(0), imageBoundaries(aOutside).size());
    CPPUNIT_ASSERT(aWarnings.empty());
}

void VectorGradientExTest::testMapModeOriginMovesThePolygon()
{
    // A chart records its contents in a map mode translated to the position of
    // the chart.  The object moves with that origin, the shading stays local to
    // the object.
    const std::string aPage
        = exportGradientExPage(trianglePolygon(), linearGradient(), Point(2000, 3000));

    CPPUNIT_ASSERT_EQUAL(size_t(1), countOf(aPage, "<ofd:PathObject"));
    CPPUNIT_ASSERT(aPage.find("Rule=\"Even-Odd\"") != std::string::npos);
    const Boundary aBoundary = pathBoundary(aPage);
    CPPUNIT_ASSERT_DOUBLES_EQUAL(30.0, aBoundary.x, 0.02);
    CPPUNIT_ASSERT_DOUBLES_EQUAL(40.0, aBoundary.y, 0.02);
    CPPUNIT_ASSERT_DOUBLES_EQUAL(40.0, aBoundary.width, 0.02);
    CPPUNIT_ASSERT_DOUBLES_EQUAL(30.0, aBoundary.height, 0.02);

    const Shading aShading = parseShading(aPage);
    CPPUNIT_ASSERT_DOUBLES_EQUAL(20.0, aShading.start[0], 0.02);
    CPPUNIT_ASSERT_DOUBLES_EQUAL(0.0, aShading.start[1], 0.02);
    CPPUNIT_ASSERT_DOUBLES_EQUAL(20.0, aShading.end[0], 0.02);
    CPPUNIT_ASSERT_DOUBLES_EQUAL(30.0, aShading.end[1], 0.02);

    // The geometry stays the triangle of the action, only its position follows
    // the recorded origin.
    const std::string aData = abbreviatedData(aPage);
    CPPUNIT_ASSERT(aData.find("L 40 0") != std::string::npos);
    CPPUNIT_ASSERT(aData.find("L 20 30") != std::string::npos);
}

void VectorGradientExTest::testGradientInsideATransparentGroup()
{
    // A polygon gradient of a transparency group keeps the group alpha and
    // stays a vector object.
    const tools::Rectangle aGroup(Point(2000, 3000), Size(4000, 5000));
    GDIMetaFile aContent;
    {
        ScopedVclPtrInstance<VirtualDevice> aDevice;
        aDevice->SetOutputSizePixel(Size(1200, 1200));
        aContent.Record(aDevice.get());
        aDevice->SetMapMode(MapMode(MapUnit::Map100thMM));
        aDevice->DrawGradient(trianglePolygon(), linearGradient());
        aContent.Stop();
    }
    aContent.SetPrefMapMode(
        MapMode(MapUnit::Map100thMM, aGroup.TopLeft(), Fraction(1), Fraction(1)));
    aContent.SetPrefSize(aGroup.GetSize());

    Gradient aMask(css::awt::GradientStyle::GradientStyle_LINEAR, ::Color(128, 128, 128),
                   ::Color(128, 128, 128));
    aMask.SetSteps(2);

    GDIMetaFile aPage;
    aPage.SetPrefMapMode(MapMode(MapUnit::Map100thMM));
    aPage.SetPrefSize(Size(21000, 29700));
    aPage.AddAction(
        new MetaFloatTransparentAction(aContent, aGroup.TopLeft(), aGroup.GetSize(), aMask));

    std::vector<filter::ofd::Package::Warning> aWarnings;
    const std::string aPackage = exportPackage(aPage, &aWarnings);
    CPPUNIT_ASSERT(!aPackage.empty());
    const std::string aPageXml = ofdtest::readPage(aPackage, 0);
    CPPUNIT_ASSERT(!aPageXml.empty());

    CPPUNIT_ASSERT_EQUAL(size_t(0), imageBoundaries(aPageXml).size());
    CPPUNIT_ASSERT_EQUAL(size_t(1), countOf(aPageXml, "<ofd:PathObject"));
    // The mask grey level 128 is a 50 % transparency.
    CPPUNIT_ASSERT(aPageXml.find("Alpha=\"127\"") != std::string::npos);
    CPPUNIT_ASSERT(parseShading(aPageXml).found);
}

CPPUNIT_TEST_SUITE_REGISTRATION(RasterFallbackTest);
CPPUNIT_TEST_SUITE_REGISTRATION(VectorGradientTest);
CPPUNIT_TEST_SUITE_REGISTRATION(VectorGradientExTest);
}

/* vim:set shiftwidth=4 softtabstop=4 expandtab: */
