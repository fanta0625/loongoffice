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

std::string exportPackage(const GDIMetaFile& rPage)
{
    utl::TempFileNamed aTarget;
    aTarget.EnableKillingFile();

    filter::ofd::Package aPackage;
    aPackage.startPage(210.0, 297.0);
    filter::ofd::MetaFileMapper aMapper(aPackage, 0, 210.0, 297.0);
    aMapper.map(rPage);
    aPackage.endPage();

    OUString aError;
    if (!aPackage.store(aTarget.GetURL(), aError))
        return {};

    std::string aPackageContent;
    if (!ofdtest::readAll(aTarget.GetURL(), aPackageContent))
        return {};
    return aPackageContent;
}

Gradient linearGradient()
{
    Gradient aGradient(css::awt::GradientStyle::GradientStyle_LINEAR, ::Color(0xff, 0x00, 0x00),
                       ::Color(0x00, 0x00, 0xff));
    aGradient.SetAngle(Degree10(0));
    return aGradient;
}

/** Records a gradient in 1/100 mm behind a rectangular clip. */
GDIMetaFile clippedGradientPage(const tools::Rectangle& rClip, const tools::Rectangle& rRect)
{
    ScopedVclPtrInstance<VirtualDevice> aDevice;
    aDevice->SetOutputSizePixel(Size(1200, 1200));

    GDIMetaFile aPage;
    aPage.Record(aDevice.get());
    aDevice->Push();
    aDevice->SetMapMode(MapMode(MapUnit::Map100thMM));
    aDevice->IntersectClipRegion(vcl::Region(rClip));
    aDevice->DrawGradient(rRect, linearGradient());
    aDevice->Pop();
    aPage.Stop();
    return aPage;
}

/** Records a gradient in 1/100 mm, optionally with a translated map mode like
    a chart does for its contents. */
GDIMetaFile gradientPage(const tools::Rectangle& rRect, const Point& rOrigin = Point())
{
    ScopedVclPtrInstance<VirtualDevice> aDevice;
    aDevice->SetOutputSizePixel(Size(1200, 1200));

    GDIMetaFile aPage;
    aPage.Record(aDevice.get());
    aDevice->Push();
    aDevice->SetMapMode(MapMode(MapUnit::Map100thMM, rOrigin, Fraction(1), Fraction(1)));
    aDevice->DrawGradient(rRect, linearGradient());
    aDevice->Pop();
    aPage.Stop();
    return aPage;
}

/** A page with one non-rectangular gradient.  VCL records such a gradient as
    an XGRAD sequence with a GRADIENTEX action for the polygon. */
GDIMetaFile gradientExPage()
{
    const std::vector<Point> aPoints{ Point(1000, 1000), Point(5000, 1000),
                                      Point(3000, 4000) };
    tools::Polygon aPolygon(sal_uInt16(aPoints.size()), aPoints.data());
    tools::PolyPolygon aPolyPolygon(aPolygon);

    ScopedVclPtrInstance<VirtualDevice> aDevice;
    aDevice->SetOutputSizePixel(Size(1200, 1200));

    GDIMetaFile aPage;
    aPage.Record(aDevice.get());
    aDevice->Push();
    aDevice->SetMapMode(MapMode(MapUnit::Map100thMM));
    aDevice->DrawGradient(aPolyPolygon, linearGradient());
    aDevice->Pop();
    aPage.Stop();
    return aPage;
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

class RasterFallbackTest : public test::BootstrapFixture
{
public:
    void testGradientUsesActionRectangle();
    void testGradientUsesMapModeOrigin();
    void testGradientIntersectsActionRectangleWithClip();
    void testGradientExUsesPolygonBounds();
    void testHatchUsesPolygonBounds();
    void testMaskScaleUsesActionRectangle();
    void testMaskScalePartUsesDestinationRectangle();

    CPPUNIT_TEST_SUITE(RasterFallbackTest);
    CPPUNIT_TEST(testGradientUsesActionRectangle);
    CPPUNIT_TEST(testGradientUsesMapModeOrigin);
    CPPUNIT_TEST(testGradientIntersectsActionRectangleWithClip);
    CPPUNIT_TEST(testGradientExUsesPolygonBounds);
    CPPUNIT_TEST(testHatchUsesPolygonBounds);
    CPPUNIT_TEST(testMaskScaleUsesActionRectangle);
    CPPUNIT_TEST(testMaskScalePartUsesDestinationRectangle);
    CPPUNIT_TEST_SUITE_END();
};

void RasterFallbackTest::testGradientUsesActionRectangle()
{
    const std::string aPackage
        = exportPackage(gradientPage(tools::Rectangle(1000, 1000, 3000, 2000)));
    CPPUNIT_ASSERT(!aPackage.empty());
    const std::string aPage = ofdtest::readPage(aPackage, 0);
    CPPUNIT_ASSERT(!aPage.empty());

    const std::vector<Boundary> aBoundaries = imageBoundaries(aPage);
    CPPUNIT_ASSERT_EQUAL(size_t(1), aBoundaries.size());
    // The gradient fills (10,10)..(30,20) mm, not the whole page or clip.
    CPPUNIT_ASSERT_DOUBLES_EQUAL(10.0, aBoundaries[0].x, 0.02);
    CPPUNIT_ASSERT_DOUBLES_EQUAL(10.0, aBoundaries[0].y, 0.02);
    CPPUNIT_ASSERT_DOUBLES_EQUAL(20.0, aBoundaries[0].width, 0.02);
    CPPUNIT_ASSERT_DOUBLES_EQUAL(10.0, aBoundaries[0].height, 0.02);
}

void RasterFallbackTest::testGradientUsesMapModeOrigin()
{
    // A chart records its contents in a map mode translated to the position of
    // the chart.  The rasterised image has to honour that origin, otherwise the
    // gradient is moved by the offset of the chart on the page (and can even
    // miss the image completely).
    const std::string aPackage
        = exportPackage(gradientPage(tools::Rectangle(1000, 1000, 3000, 2000), Point(2000, 3000)));
    CPPUNIT_ASSERT(!aPackage.empty());
    const std::string aPage = ofdtest::readPage(aPackage, 0);
    CPPUNIT_ASSERT(!aPage.empty());

    const std::vector<Boundary> aBoundaries = imageBoundaries(aPage);
    CPPUNIT_ASSERT_EQUAL(size_t(1), aBoundaries.size());
    CPPUNIT_ASSERT_DOUBLES_EQUAL(30.0, aBoundaries[0].x, 0.02);
    CPPUNIT_ASSERT_DOUBLES_EQUAL(40.0, aBoundaries[0].y, 0.02);
    CPPUNIT_ASSERT_DOUBLES_EQUAL(20.0, aBoundaries[0].width, 0.02);
    CPPUNIT_ASSERT_DOUBLES_EQUAL(10.0, aBoundaries[0].height, 0.02);

    std::string aPng;
    CPPUNIT_ASSERT(ofdtest::readEntry(aPackage, "Doc_0/Res/image_0.png", aPng));
    SvMemoryStream aStream(aPng.data(), aPng.size(), StreamMode::READ);
    vcl::PngImageReader aReader(aStream);
    const Bitmap aBitmap = aReader.read();
    CPPUNIT_ASSERT(!aBitmap.IsEmpty());
    CPPUNIT_ASSERT(aBitmap.HasAlpha());

    BitmapScopedReadAccess aAccess(aBitmap);
    const Size aSize = aBitmap.GetSizePixel();
    const Color aLeft = aAccess->GetPixel(aSize.Height() / 2, 2);
    const Color aRight = aAccess->GetPixel(aSize.Height() / 2, aSize.Width() - 3);
    // The origin bug left the target empty; the fixed replay covers it.
    CPPUNIT_ASSERT(aLeft.GetAlpha() > 10);
    CPPUNIT_ASSERT(aRight.GetAlpha() > 10);
}

void RasterFallbackTest::testGradientIntersectsActionRectangleWithClip()
{
    // The clip limits the affected area but is not the filled shape: the image
    // is the intersection of clip (10,10)..(30,20) and gradient
    // (20,15)..(50,35) mm.
    const std::string aPackage = exportPackage(
        clippedGradientPage(tools::Rectangle(1000, 1000, 3000, 2000),
                            tools::Rectangle(2000, 1500, 5000, 3500)));
    CPPUNIT_ASSERT(!aPackage.empty());
    const std::string aPage = ofdtest::readPage(aPackage, 0);
    CPPUNIT_ASSERT(!aPage.empty());

    const std::vector<Boundary> aBoundaries = imageBoundaries(aPage);
    CPPUNIT_ASSERT_EQUAL(size_t(1), aBoundaries.size());
    CPPUNIT_ASSERT_DOUBLES_EQUAL(20.0, aBoundaries[0].x, 0.02);
    CPPUNIT_ASSERT_DOUBLES_EQUAL(15.0, aBoundaries[0].y, 0.02);
    CPPUNIT_ASSERT_DOUBLES_EQUAL(10.0, aBoundaries[0].width, 0.02);
    CPPUNIT_ASSERT_DOUBLES_EQUAL(5.0, aBoundaries[0].height, 0.02);
}

void RasterFallbackTest::testGradientExUsesPolygonBounds()
{
    const std::string aPackage = exportPackage(gradientExPage());
    CPPUNIT_ASSERT(!aPackage.empty());
    const std::string aPage = ofdtest::readPage(aPackage, 0);
    CPPUNIT_ASSERT(!aPage.empty());

    const std::vector<Boundary> aBoundaries = imageBoundaries(aPage);
    CPPUNIT_ASSERT(!aBoundaries.empty());
    // The GRADIENTEX falls back to the bounding box of its triangle
    // (10,10)..(50,40) mm, not to the page or the clip.
    const Boundary& rBox = aBoundaries[0];
    CPPUNIT_ASSERT_DOUBLES_EQUAL(10.0, rBox.x, 0.02);
    CPPUNIT_ASSERT_DOUBLES_EQUAL(10.0, rBox.y, 0.02);
    CPPUNIT_ASSERT_DOUBLES_EQUAL(40.0, rBox.width, 0.02);
    CPPUNIT_ASSERT_DOUBLES_EQUAL(30.0, rBox.height, 0.02);
}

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

CPPUNIT_TEST_SUITE_REGISTRATION(RasterFallbackTest);
}

/* vim:set shiftwidth=4 softtabstop=4 expandtab: */
