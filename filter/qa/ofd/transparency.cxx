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
    void testUniformMaskCompositesOverlappingObjects();
    void testGradientMaskIsReplayed();
    void testOffsetAndClipOfTransparentGroup();

    CPPUNIT_TEST_SUITE(TransparencyTest);
    CPPUNIT_TEST(testUniformMaskKeepsVectorObjects);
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
