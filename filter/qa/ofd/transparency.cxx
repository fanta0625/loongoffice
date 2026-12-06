/* -*- Mode: C++; tab-width: 4; indent-tabs-mode: nil; c-basic-offset: 4 -*- */
/*
 * This file is part of the LibreOffice project.
 *
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 */

#include <sal/config.h>

#include "metafilemapper.hxx"
#include "zipreader.hxx"

#include <filter/ofd/OfdPackage.hxx>

#include <tools/degree.hxx>
#include <tools/fract.hxx>
#include <tools/stream.hxx>
#include <unotools/tempfile.hxx>
#include <vcl/bitmap.hxx>
#include <vcl/filter/PngImageReader.hxx>
#include <vcl/gdimtf.hxx>
#include <vcl/gradient.hxx>
#include <vcl/metaact.hxx>
#include <vcl/virdev.hxx>

#include <test/bootstrapfixture.hxx>

#include <cppunit/extensions/HelperMacros.h>

#include <string>
#include <vector>

namespace
{
/// A pure red, unlike the dark tools::COL_RED.
constexpr ::Color aRed(0xff, 0x00, 0x00);
constexpr ::Color aBlue(0x00, 0x00, 0xff);

/// One recorded page with a single float transparent group.
GDIMetaFile pageWithGroup(const GDIMetaFile& rContent, const tools::Rectangle& rGroup,
                          const ::Gradient& rMask,
                          const tools::Rectangle* pClip = nullptr)
{
    GDIMetaFile aPage;
    aPage.SetPrefMapMode(MapMode(MapUnit::Map100thMM));
    aPage.SetPrefSize(Size(21000, 29700));
    if (pClip)
        aPage.AddAction(new MetaISectRectClipRegionAction(*pClip));
    aPage.AddAction(new MetaFloatTransparentAction(rContent, rGroup.TopLeft(), rGroup.GetSize(),
                                                   rMask));
    return aPage;
}

/** Content metafile as the metafile processor records it: the drawing
    operations keep the page coordinates, the preferred map mode carries the
    origin of the group. */
GDIMetaFile contentMetafile(const tools::Rectangle& rGroup, const std::vector<::Color>& rFills)
{
    GDIMetaFile aContent;
    aContent.SetPrefMapMode(MapMode(MapUnit::Map100thMM, rGroup.TopLeft(), Fraction(1),
                                     Fraction(1)));
    aContent.SetPrefSize(rGroup.GetSize());
    for (const auto& rFill : rFills)
    {
        aContent.AddAction(new MetaFillColorAction(rFill, true));
        aContent.AddAction(new MetaRectAction(rGroup));
    }
    return aContent;
}

::Gradient uniformMask(sal_uInt8 nTransparency)
{
    ::Gradient aGradient;
    aGradient.SetStyle(css::awt::GradientStyle_LINEAR);
    aGradient.SetStartColor(::Color(nTransparency, nTransparency, nTransparency));
    aGradient.SetEndColor(::Color(nTransparency, nTransparency, nTransparency));
    aGradient.SetAngle(Degree10(0));
    aGradient.SetBorder(0);
    aGradient.SetStartIntensity(100);
    aGradient.SetEndIntensity(100);
    aGradient.SetSteps(2);
    return aGradient;
}

/// Black is opaque, white fully transparent: the mask VCL builds for a
/// transparency gradient.
::Gradient gradientMask()
{
    ::Gradient aGradient;
    aGradient.SetStyle(css::awt::GradientStyle_LINEAR);
    aGradient.SetStartColor(::Color(0, 0, 0));
    aGradient.SetEndColor(::Color(255, 255, 255));
    aGradient.SetAngle(Degree10(0));
    aGradient.SetBorder(0);
    aGradient.SetStartIntensity(100);
    aGradient.SetEndIntensity(100);
    aGradient.SetSteps(64);
    return aGradient;
}

class TransparencyTest : public test::BootstrapFixture
{
public:
    void testUniformMaskKeepsVectorObjects();
    void testUniformMaskScalesInnerMetafile();
    void testUniformMaskCompositesOverlappingObjects();
    void testGradientMaskIsReplayed();
    void testOffsetAndClipOfTransparentGroup();

    CPPUNIT_TEST_SUITE(TransparencyTest);
    CPPUNIT_TEST(testUniformMaskKeepsVectorObjects);
    CPPUNIT_TEST(testUniformMaskScalesInnerMetafile);
    CPPUNIT_TEST(testUniformMaskCompositesOverlappingObjects);
    CPPUNIT_TEST(testGradientMaskIsReplayed);
    CPPUNIT_TEST(testOffsetAndClipOfTransparentGroup);
    CPPUNIT_TEST_SUITE_END();

private:
    /// Maps one page and returns the content part of the written package.
    static std::string mapPage(const GDIMetaFile& rPage, std::vector<filter::ofd::Package::Warning>* pWarnings = nullptr);
};

std::string TransparencyTest::mapPage(const GDIMetaFile& rPage,
                                      std::vector<filter::ofd::Package::Warning>* pWarnings)
{
    filter::ofd::Package aPackage;
    aPackage.startPage(210.0, 297.0);
    filter::ofd::MetaFileMapper aMapper(aPackage, 0, 210.0, 297.0);
    aMapper.map(rPage);
    aPackage.endPage();
    if (pWarnings)
        *pWarnings = aPackage.getWarnings();

    utl::TempFileNamed aTarget;
    aTarget.EnableKillingFile();
    OUString aError;
    if (!aPackage.store(aTarget.GetURL(), aError))
        return {};
    std::string aZip;
    if (!ofdtest::readAll(aTarget.GetURL(), aZip))
        return {};
    return ofdtest::readPage(aZip, 0);
}

void TransparencyTest::testUniformMaskKeepsVectorObjects()
{
    // Half transparent red square, a 1/2 transparency of 0.5 is a mask grey
    // level of 128 in VCL.
    const tools::Rectangle aGroup(Point(2000, 3000), Size(4000, 5000));
    const GDIMetaFile aContent = contentMetafile(aGroup, { aRed });
    const GDIMetaFile aPage = pageWithGroup(aContent, aGroup, uniformMask(128));

    std::vector<filter::ofd::Package::Warning> aWarnings;
    const std::string aPageXml = mapPage(aPage, &aWarnings);

    // A single object keeps the group compositing semantics as a vector object.
    CPPUNIT_ASSERT(aPageXml.find("<ofd:PathObject") != std::string::npos);
    CPPUNIT_ASSERT(aPageXml.find("<ofd:ImageObject") == std::string::npos);
    CPPUNIT_ASSERT(aPageXml.find("Boundary=\"20 30 40 50\"")
                   != std::string::npos);
    // alpha = 255 - 128 = 127
    CPPUNIT_ASSERT(aPageXml.find("Alpha=\"127\"") != std::string::npos);
    CPPUNIT_ASSERT(aPageXml.find("Value=\"255 0 0\"") != std::string::npos);
    // Nothing was degraded.
    CPPUNIT_ASSERT(aWarnings.empty());
}

void TransparencyTest::testUniformMaskScalesInnerMetafile()
{
    // The content metafile has its own preferred size and coordinate system: its
    // preferred origin is (1000, 2000) and its preferred size is 2000 x 1000,
    // while the group is drawn at (5000, 4000) with 4000 x 2000.  VCL maps the
    // preferred size onto the target size and the preferred origin onto the
    // target origin, so the content is moved and scaled at once.
    const tools::Rectangle aTarget(Point(5000, 4000), Size(4000, 2000));
    GDIMetaFile aContent;
    aContent.SetPrefMapMode(
        MapMode(MapUnit::Map100thMM, Point(1000, 2000), Fraction(1), Fraction(1)));
    aContent.SetPrefSize(Size(2000, 1000));
    // Two objects that do not cover each other inside the group: they may keep
    // the group compositing semantics as vector objects.
    aContent.AddAction(new MetaFillColorAction(aRed, true));
    aContent.AddAction(new MetaRectAction(tools::Rectangle(Point(1000, 2000), Size(800, 1000))));
    aContent.AddAction(new MetaFillColorAction(aBlue, true));
    aContent.AddAction(new MetaRectAction(tools::Rectangle(Point(2000, 2500), Size(1000, 400))));

    GDIMetaFile aPage = pageWithGroup(aContent, aTarget, uniformMask(128));

    std::vector<filter::ofd::Package::Warning> aWarnings;
    const std::string aPageXml = mapPage(aPage, &aWarnings);

    // Both objects stay vector objects, scaled to twice their recorded size and
    // moved to the target rectangle.
    const size_t nFirst = aPageXml.find("<ofd:PathObject");
    CPPUNIT_ASSERT(nFirst != std::string::npos);
    CPPUNIT_ASSERT(aPageXml.find("<ofd:PathObject", nFirst + 1) != std::string::npos);
    CPPUNIT_ASSERT(aPageXml.find("<ofd:ImageObject") == std::string::npos);
    // (1000, 2000) with 800 x 1000 becomes (5000, 4000) with 1600 x 2000.
    CPPUNIT_ASSERT(aPageXml.find("Boundary=\"50 40 16 20\"") != std::string::npos);
    // (2000, 2500) with 1000 x 400 becomes (7000, 5000) with 2000 x 800.
    CPPUNIT_ASSERT(aPageXml.find("Boundary=\"70 50 20 8\"") != std::string::npos);
    CPPUNIT_ASSERT(aPageXml.find("Alpha=\"127\"") != std::string::npos);
    CPPUNIT_ASSERT(aPageXml.find("Value=\"255 0 0\"") != std::string::npos);
    CPPUNIT_ASSERT(aPageXml.find("Value=\"0 0 255\"") != std::string::npos);
    CPPUNIT_ASSERT(aWarnings.empty());

    // The VCL replay of the same action is the reference: VCL maps the preferred
    // size of the content metafile onto the target rectangle and its preferred
    // origin onto the target origin.  The device has one pixel per millimetre,
    // so the painted pixels can be compared with the OFD boundaries.
    ScopedVclPtrInstance<VirtualDevice> aDevice(DeviceFormat::WITH_ALPHA);
    const Size aPixels(210, 297);
    aDevice->SetOutputSizePixel(aPixels);
    const Fraction aPixelScale(2540, 100 * aDevice->GetDPIX());
    aDevice->SetMapMode(MapMode(MapUnit::Map100thMM, Point(), aPixelScale, aPixelScale));
    aDevice->Erase();
    aPage.WindStart();
    aPage.Play(*aDevice);
    // GetBitmap() takes logical units, which are the page units again.
    aDevice->SetMapMode(MapMode(MapUnit::MapPixel));
    const Bitmap aReplay = aDevice->GetBitmap(Point(0, 0), aPixels);
    CPPUNIT_ASSERT(aReplay.HasAlpha());

    // The group is composited onto the white device background, so the mask of
    // the group shows up as a colour mixed with white.
    auto matchesReplayColor = [](const ::Color& rPixel, bool bRed) {
        if (bRed)
            return rPixel.GetRed() > 200 && rPixel.GetGreen() < 180
                   && rPixel.GetBlue() < 180;
        return rPixel.GetBlue() > 200 && rPixel.GetRed() < 180 && rPixel.GetGreen() < 180;
    };
    auto replayBox = [&aReplay, &aPixels, &matchesReplayColor](bool bRed) {
        tools::Rectangle aBox;
        for (sal_Int32 y = 0; y < aPixels.Height(); ++y)
        {
            for (sal_Int32 x = 0; x < aPixels.Width(); ++x)
            {
                if (!matchesReplayColor(aReplay.GetPixelColor(x, y), bRed))
                    continue;
                const tools::Rectangle aPixel(Point(x, y), Size(1, 1));
                aBox = aBox.IsEmpty() ? aPixel : aBox.Union(aPixel);
            }
        }
        return aBox;
    };

    const tools::Rectangle aRedBox = replayBox(true);
    const tools::Rectangle aBlueBox = replayBox(false);
    // The red object covers (50, 40) with 16 x 20 mm, the blue one (70, 50) with
    // 20 x 8 mm; allow one pixel for the antialiased edge.
    CPPUNIT_ASSERT(!aRedBox.IsEmpty());
    CPPUNIT_ASSERT(!aBlueBox.IsEmpty());
    CPPUNIT_ASSERT_LESS(tools::Long(2), std::abs(aRedBox.Left() - 50));
    CPPUNIT_ASSERT_LESS(tools::Long(2), std::abs(aRedBox.Top() - 40));
    CPPUNIT_ASSERT_LESS(tools::Long(3), std::abs(aRedBox.GetWidth() - 16));
    CPPUNIT_ASSERT_LESS(tools::Long(3), std::abs(aRedBox.GetHeight() - 20));
    CPPUNIT_ASSERT_LESS(tools::Long(2), std::abs(aBlueBox.Left() - 70));
    CPPUNIT_ASSERT_LESS(tools::Long(2), std::abs(aBlueBox.Top() - 50));
    CPPUNIT_ASSERT_LESS(tools::Long(3), std::abs(aBlueBox.GetWidth() - 20));
    CPPUNIT_ASSERT_LESS(tools::Long(3), std::abs(aBlueBox.GetHeight() - 8));

    // Nothing was painted outside the group: neither in the gap between the two
    // objects, nor at the recorded coordinates of the content, nor beside the
    // target rectangle.
    CPPUNIT_ASSERT(!matchesReplayColor(aReplay.GetPixelColor(68, 50), true));
    CPPUNIT_ASSERT(!matchesReplayColor(aReplay.GetPixelColor(68, 50), false));
    CPPUNIT_ASSERT(!matchesReplayColor(aReplay.GetPixelColor(15, 25), true));
    CPPUNIT_ASSERT(!matchesReplayColor(aReplay.GetPixelColor(15, 25), false));
    CPPUNIT_ASSERT(!matchesReplayColor(aReplay.GetPixelColor(95, 45), true));
    CPPUNIT_ASSERT(!matchesReplayColor(aReplay.GetPixelColor(55, 75), false));
}

void TransparencyTest::testUniformMaskCompositesOverlappingObjects()
{
    // Two opaque objects that cover each other: blending them one by one would
    // show the overlap darker than the rest of the group.
    const tools::Rectangle aGroup(Point(2000, 3000), Size(6000, 5000));
    GDIMetaFile aContent;
    aContent.SetPrefMapMode(MapMode(MapUnit::Map100thMM, aGroup.TopLeft(), Fraction(1),
                                     Fraction(1)));
    aContent.SetPrefSize(aGroup.GetSize());
    aContent.AddAction(new MetaFillColorAction(aRed, true));
    aContent.AddAction(new MetaRectAction(tools::Rectangle(Point(2000, 3000), Size(4000, 5000))));
    aContent.AddAction(new MetaFillColorAction(aBlue, true));
    aContent.AddAction(new MetaRectAction(tools::Rectangle(Point(5000, 5000), Size(3000, 3000))));
    const GDIMetaFile aPage = pageWithGroup(aContent, aGroup, uniformMask(128));

    std::vector<filter::ofd::Package::Warning> aWarnings;
    const std::string aPageXml = mapPage(aPage, &aWarnings);

    // The group is composited first and becomes one image of the group area.
    CPPUNIT_ASSERT(aPageXml.find("<ofd:PathObject") == std::string::npos);
    CPPUNIT_ASSERT(aPageXml.find("<ofd:ImageObject") != std::string::npos);
    CPPUNIT_ASSERT(aPageXml.find("Boundary=\"20 30 60 50\"")
                   != std::string::npos);
    CPPUNIT_ASSERT_EQUAL(size_t(1), aWarnings.size());
    CPPUNIT_ASSERT_EQUAL(sal_Int32(0), aWarnings[0].page);
    CPPUNIT_ASSERT_EQUAL(u"transparency-group"_ustr, aWarnings[0].kind);
}

void TransparencyTest::testGradientMaskIsReplayed()
{
    // A transparency gradient has no vector counterpart: the whole operation is
    // replayed, including its position and its size.
    const tools::Rectangle aGroup(Point(5000, 6000), Size(4000, 3000));
    const GDIMetaFile aContent = contentMetafile(aGroup, { aRed });
    const GDIMetaFile aPage = pageWithGroup(aContent, aGroup, gradientMask());

    std::vector<filter::ofd::Package::Warning> aWarnings;
    const std::string aPageXml = mapPage(aPage, &aWarnings);

    CPPUNIT_ASSERT(aPageXml.find("<ofd:PathObject") == std::string::npos);
    CPPUNIT_ASSERT(aPageXml.find("<ofd:ImageObject") != std::string::npos);
    // The image covers the group rectangle of the page, not the page origin.
    CPPUNIT_ASSERT(aPageXml.find("Boundary=\"50 60 40 30\"")
                   != std::string::npos);
    CPPUNIT_ASSERT_EQUAL(size_t(1), aWarnings.size());
    CPPUNIT_ASSERT_EQUAL(u"transparency-gradient"_ustr, aWarnings[0].kind);
    CPPUNIT_ASSERT_EQUAL(sal_Int32(0), aWarnings[0].page);

    // The mask keeps VCL's gradient: opaque at the start, transparent at the
    // end of the gradient, and no other pixel is fully transparent.
    std::string aZip;
    {
        filter::ofd::Package aPackage;
        aPackage.startPage(210.0, 297.0);
        filter::ofd::MetaFileMapper aMapper(aPackage, 0, 210.0, 297.0);
        aMapper.map(aPage);
        aPackage.endPage();
        utl::TempFileNamed aTarget;
        aTarget.EnableKillingFile();
        OUString aError;
        CPPUNIT_ASSERT(aPackage.store(aTarget.GetURL(), aError));
        CPPUNIT_ASSERT(ofdtest::readAll(aTarget.GetURL(), aZip));
    }
    std::string aImage;
    CPPUNIT_ASSERT(ofdtest::readEntry(aZip, "Doc_0/Res/image_0.png", aImage));

    SvMemoryStream aStream(aImage.data(), aImage.size(), StreamMode::READ);
    vcl::PngImageReader aReader(aStream);
    Bitmap aBitmap;
    CPPUNIT_ASSERT(aReader.read(aBitmap));
    CPPUNIT_ASSERT(aBitmap.HasAlpha());
    const Size aSize = aBitmap.GetSizePixel();
    CPPUNIT_ASSERT(aSize.Width() > 100 && aSize.Height() > 100);

    const sal_Int32 nX = aSize.Width() / 2;
    const ::Color aTop = aBitmap.GetPixelColor(nX, 2);
    const ::Color aMiddle = aBitmap.GetPixelColor(nX, aSize.Height() / 2);
    const ::Color aBottom = aBitmap.GetPixelColor(nX, aSize.Height() - 3);
    // The gradient runs from the top (black = opaque) to the bottom (white =
    // transparent).
    CPPUNIT_ASSERT_GREATER(sal_uInt8(200), aTop.GetAlpha());
    CPPUNIT_ASSERT_LESS(sal_uInt8(200), aMiddle.GetAlpha());
    CPPUNIT_ASSERT_LESS(sal_uInt8(55), aBottom.GetAlpha());
    CPPUNIT_ASSERT_GREATER(aBottom.GetAlpha(), aTop.GetAlpha());

    // The semi transparent area keeps the red of the group content.
    CPPUNIT_ASSERT_GREATER(sal_uInt8(200), aTop.GetRed());
    CPPUNIT_ASSERT_LESS(sal_uInt8(55), aTop.GetGreen());
    CPPUNIT_ASSERT_LESS(sal_uInt8(55), aTop.GetBlue());
}

void TransparencyTest::testOffsetAndClipOfTransparentGroup()
{
    // The group reaches beyond the clip area of the recording.
    const tools::Rectangle aGroup(Point(4000, 4000), Size(6000, 8000));
    GDIMetaFile aContent;
    aContent.SetPrefMapMode(MapMode(MapUnit::Map100thMM, aGroup.TopLeft(), Fraction(1),
                                     Fraction(1)));
    aContent.SetPrefSize(aGroup.GetSize());
    aContent.AddAction(new MetaFillColorAction(aRed, true));
    aContent.AddAction(new MetaRectAction(tools::Rectangle(Point(4000, 4000), Size(5000, 7000))));
    aContent.AddAction(new MetaFillColorAction(aBlue, true));
    aContent.AddAction(new MetaRectAction(tools::Rectangle(Point(6000, 6000), Size(4000, 3000))));

    // Clip to a smaller area, which must become the range of the fallback.
    const tools::Rectangle aClip(Point(5500, 6500), Size(2000, 2000));
    const GDIMetaFile aPage = pageWithGroup(aContent, aGroup, uniformMask(128), &aClip);

    const std::string aClipped = mapPage(aPage);
    CPPUNIT_ASSERT(aClipped.find("<ofd:ImageObject") != std::string::npos);
    CPPUNIT_ASSERT(aClipped.find("Boundary=\"55 65 20 20\"")
                   != std::string::npos);
}

CPPUNIT_TEST_SUITE_REGISTRATION(TransparencyTest);
}

/* vim:set shiftwidth=4 softtabstop=4 expandtab: */
