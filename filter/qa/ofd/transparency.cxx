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

#include <basegfx/range/b2drange.hxx>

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
#include <vcl/wall.hxx>

#include <test/bootstrapfixture.hxx>

#include <cppunit/extensions/HelperMacros.h>

#include <cmath>
#include <functional>
#include <string>
#include <vector>

namespace
{
/// A pure red, unlike the dark tools::COL_RED.
constexpr ::Color aRed(0xff, 0x00, 0x00);
constexpr ::Color aBlue(0x00, 0x00, 0xff);
constexpr ::Color aGreen(0x00, 0xc8, 0x00);
constexpr ::Color aYellow(0xff, 0xff, 0x00);
constexpr ::Color aMagenta(0xff, 0x00, 0xff);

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

size_t countOf(const std::string& rText, const std::string& rNeedle)
{
    size_t nCount = 0;
    for (size_t nPos = rText.find(rNeedle); nPos != std::string::npos;
         nPos = rText.find(rNeedle, nPos + 1))
        ++nCount;
    return nCount;
}

/// A page replayed with VCL on a device with the natural map mode of the
/// metafile: the resolution of the device and of the buffer VCL uses for a
/// transparency group is the same, which makes the replay the reference for the
/// position and the size of the mapped objects.
struct Replay
{
    Bitmap bitmap;
    Size pixels;
    double pixelsPerMM = 0.0;
};

Replay replayPage(GDIMetaFile& rPage, const Size& rPageMM)
{
    Replay aReplay;
    ScopedVclPtrInstance<VirtualDevice> aDevice(DeviceFormat::WITH_ALPHA);
    aReplay.pixelsPerMM = aDevice->GetDPIX() / 25.4;
    aReplay.pixels = Size(std::lround(rPageMM.Width() * aReplay.pixelsPerMM),
                          std::lround(rPageMM.Height() * aReplay.pixelsPerMM));
    aDevice->SetOutputSizePixel(aReplay.pixels);
    aDevice->SetMapMode(MapMode(MapUnit::Map100thMM));
    // A group is composited onto the page, so a half transparent fill shows up
    // as a mix with white.
    aDevice->SetBackground(Wallpaper(COL_WHITE));
    aDevice->Erase();
    rPage.WindStart();
    rPage.Play(*aDevice);
    rPage.WindStart();
    // GetBitmap() takes pixels, and the map mode of the replay is not needed any
    // more.
    aDevice->SetMapMode(MapMode(MapUnit::MapPixel));
    aReplay.bitmap = aDevice->GetBitmap(Point(0, 0), aReplay.pixels);
    return aReplay;
}

/// Bounding boxes of the pixels that show one of the given colours.  The
/// rendering is scanned once for all of them.
std::vector<tools::Rectangle> colorBoxes(const Replay& rReplay,
                                         const std::vector<bool (*)(const ::Color&)>& rShows)
{
    std::vector<tools::Rectangle> aBoxes(rShows.size());
    for (sal_Int32 y = 0; y < rReplay.pixels.Height(); ++y)
    {
        for (sal_Int32 x = 0; x < rReplay.pixels.Width(); ++x)
        {
            const ::Color aColor = rReplay.bitmap.GetPixelColor(x, y);
            for (size_t i = 0; i < rShows.size(); ++i)
            {
                if (!rShows[i](aColor))
                    continue;
                const tools::Rectangle aPixel(Point(x, y), Size(1, 1));
                aBoxes[i] = aBoxes[i].IsEmpty() ? aPixel : aBoxes[i].Union(aPixel);
            }
        }
    }
    return aBoxes;
}

// A colour as it appears after the half transparent mask of a group composited
// it onto the white page: the channels of the fill keep their value.
bool showsRed(const ::Color& rColor)
{
    return rColor.GetRed() > 200 && rColor.GetGreen() < 170 && rColor.GetBlue() < 170;
}
bool showsBlue(const ::Color& rColor)
{
    return rColor.GetBlue() > 200 && rColor.GetRed() < 170 && rColor.GetGreen() < 170;
}
bool showsGreen(const ::Color& rColor)
{
    return rColor.GetGreen() > 200 && rColor.GetRed() < 170 && rColor.GetBlue() < 170;
}
bool showsYellow(const ::Color& rColor)
{
    return rColor.GetRed() > 200 && rColor.GetGreen() > 200 && rColor.GetBlue() < 170;
}
bool showsMagenta(const ::Color& rColor)
{
    return rColor.GetRed() > 200 && rColor.GetBlue() > 200 && rColor.GetGreen() < 170;
}

/// Compares a box measured on the VCL replay with a box of the page in
/// millimetres.  The edge of a fill is antialiased and the replay device
/// quantises to its pixels, so a millimetre of tolerance is allowed.
void checkBoxNear(const tools::Rectangle& rMeasured, double nPixelsPerMM, double nX, double nY,
                  double nWidth, double nHeight, const char* pWhat)
{
    const double nTolerance = 1.0;
    CPPUNIT_ASSERT_MESSAGE(std::string(pWhat) + ": nothing was painted", !rMeasured.IsEmpty());
    const basegfx::B2DRange aMeasured(rMeasured.Left() / nPixelsPerMM,
                                     rMeasured.Top() / nPixelsPerMM,
                                     (rMeasured.Left() + rMeasured.GetWidth()) / nPixelsPerMM,
                                     (rMeasured.Top() + rMeasured.GetHeight()) / nPixelsPerMM);
    auto message = [pWhat, &aMeasured]() {
        return std::string(pWhat) + ": VCL painted (" + std::to_string(aMeasured.getMinX()) + ","
               + std::to_string(aMeasured.getMinY()) + ") "
               + std::to_string(aMeasured.getWidth()) + " x "
               + std::to_string(aMeasured.getHeight()) + " mm";
    };
    CPPUNIT_ASSERT_MESSAGE(message(), std::abs(aMeasured.getMinX() - nX) <= nTolerance);
    CPPUNIT_ASSERT_MESSAGE(message(), std::abs(aMeasured.getMinY() - nY) <= nTolerance);
    CPPUNIT_ASSERT_MESSAGE(message(), std::abs(aMeasured.getWidth() - nWidth) <= nTolerance);
    CPPUNIT_ASSERT_MESSAGE(message(), std::abs(aMeasured.getHeight() - nHeight) <= nTolerance);
}

/// Records the content metafile of a group the way the metafile processor does:
/// the drawing operations are issued on a device, so a map mode change becomes a
/// real MAPMODE action.  The preferred map mode and size tell VCL where the group
/// content is placed and how it is scaled.
GDIMetaFile recordGroupContent(const MapMode& rPrefMapMode, const Size& rPrefSize,
                               const std::function<void(OutputDevice&)>& rDraw)
{
    GDIMetaFile aContent;
    ScopedVclPtrInstance<VirtualDevice> aDevice;
    aDevice->SetOutputSizePixel(Size(16, 16));
    aDevice->SetMapMode(rPrefMapMode);
    aContent.Record(aDevice.get());
    rDraw(*aDevice);
    aContent.Stop();
    aContent.SetPrefMapMode(rPrefMapMode);
    aContent.SetPrefSize(rPrefSize);
    return aContent;
}

class TransparencyTest : public test::BootstrapFixture
{
public:
    void testUniformMaskKeepsVectorObjects();
    void testUniformMaskScalesInnerMetafile();
    void testRelativeMapModeInsideTransparentGroup();
    void testAbsoluteMapModeInsideTransparentGroup();
    void testUniformMaskCompositesOverlappingObjects();
    void testGradientMaskIsReplayed();
    void testOffsetAndClipOfTransparentGroup();

    CPPUNIT_TEST_SUITE(TransparencyTest);
    CPPUNIT_TEST(testUniformMaskKeepsVectorObjects);
    CPPUNIT_TEST(testUniformMaskScalesInnerMetafile);
    CPPUNIT_TEST(testRelativeMapModeInsideTransparentGroup);
    CPPUNIT_TEST(testAbsoluteMapModeInsideTransparentGroup);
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

void TransparencyTest::testRelativeMapModeInsideTransparentGroup()
{
    // The outer group translates and scales: the preferred origin (1000, 2000)
    // of the content metafile moves to (5000, 4000) of the page and its
    // preferred size 2000 x 1000 is scaled onto 4000 x 2000, so one content unit
    // covers 0.02 mm.
    const tools::Rectangle aTarget(Point(5000, 4000), Size(4000, 2000));
    const MapMode aPrefMapMode(MapUnit::Map100thMM, Point(1000, 2000), Fraction(1), Fraction(1));
    GDIMetaFile aContent
        = recordGroupContent(aPrefMapMode, Size(2000, 1000), [](OutputDevice& rOut) {
        // Before the switch 400 x 400 units at (1000, 2000) cover 8 x 8 mm at
        // (50, 40).
        rOut.SetFillColor(aRed);
        rOut.DrawRect(tools::Rectangle(Point(1000, 2000), Size(400, 400)));

        rOut.Push(vcl::PushFlags::ALL);
        // A relative map mode is how VCL records a scale change:
        // OutputDevice::SetMapMode() multiplies the scale of the current map
        // mode by the relative one and divides the origin of that map mode by
        // the relative scale before it adds the recorded origin.  The mapping of
        // the group therefore stays the base and the recorded coordinates become
        // twice as fine.
        rOut.SetMapMode(MapMode(MapUnit::MapRelative, Point(0, 0), Fraction(1, 2), Fraction(1, 2)));
        // 800 x 800 units at (3000, 4000) cover 8 x 8 mm at (60, 40).
        rOut.SetFillColor(aBlue);
        rOut.DrawRect(tools::Rectangle(Point(3000, 4000), Size(800, 800)));
        rOut.Pop();
        // After the pop the map mode of the group is back: 8 x 8 mm at (50, 50).
        rOut.SetFillColor(aGreen);
        rOut.DrawRect(tools::Rectangle(Point(1000, 2500), Size(400, 400)));
    });

    GDIMetaFile aPage = pageWithGroup(aContent, aTarget, uniformMask(128));

    std::vector<filter::ofd::Package::Warning> aWarnings;
    const std::string aPageXml = mapPage(aPage, &aWarnings);

    // The three objects do not cover each other, so the group keeps vector
    // objects and the mask becomes the alpha of every object.
    CPPUNIT_ASSERT_EQUAL(size_t(3), countOf(aPageXml, "<ofd:PathObject"));
    CPPUNIT_ASSERT(aPageXml.find("<ofd:ImageObject") == std::string::npos);
    CPPUNIT_ASSERT_EQUAL(size_t(3), countOf(aPageXml, "Alpha=\"127\""));
    CPPUNIT_ASSERT(aPageXml.find("Boundary=\"50 40 8 8\"") != std::string::npos);
    CPPUNIT_ASSERT(aPageXml.find("Boundary=\"60 40 8 8\"") != std::string::npos);
    CPPUNIT_ASSERT(aPageXml.find("Boundary=\"50 50 8 8\"") != std::string::npos);
    CPPUNIT_ASSERT(aWarnings.empty());

    // The replay of the same recording with VCL is the reference for the
    // position, the size and the transparency of the three objects.
    const Replay aReplay = replayPage(aPage, Size(210, 297));
    CPPUNIT_ASSERT(aReplay.bitmap.HasAlpha());
    const std::vector<tools::Rectangle> aBoxes
        = colorBoxes(aReplay, { showsRed, showsBlue, showsGreen });
    checkBoxNear(aBoxes[0], aReplay.pixelsPerMM, 50, 40, 8, 8, "object before the map mode");
    checkBoxNear(aBoxes[1], aReplay.pixelsPerMM, 60, 40, 8, 8, "object after the map mode");
    checkBoxNear(aBoxes[2], aReplay.pixelsPerMM, 50, 50, 8, 8, "object after the pop");
}

void TransparencyTest::testAbsoluteMapModeInsideTransparentGroup()
{
    // The same translate and scale as above: one content unit is 0.02 mm.
    const tools::Rectangle aTarget(Point(5000, 4000), Size(4000, 2000));
    const MapMode aPrefMapMode(MapUnit::Map100thMM, Point(1000, 2000), Fraction(1), Fraction(1));
    GDIMetaFile aContent
        = recordGroupContent(aPrefMapMode, Size(2000, 1000), [](OutputDevice& rOut) {
        // Before the switch 200 x 200 units at (1100, 2100) cover 4 x 4 mm at
        // (52, 42).
        rOut.SetFillColor(aRed);
        rOut.DrawRect(tools::Rectangle(Point(1100, 2100), Size(200, 200)));

        rOut.Push(vcl::PushFlags::ALL);
        // An absolute map mode replaces the map mode of the device the group is
        // replayed on: MetaMapModeAction::Execute() calls
        // OutputDevice::SetMapMode(), so the scaling of the group is gone.  The
        // device of a group is a buffer that covers the target rectangle and
        // starts at its top left corner, which keeps the position of the group.
        rOut.SetMapMode(MapMode(MapUnit::Map100thMM, Point(0, 0), Fraction(1), Fraction(1)));
        // 400 x 400 units now cover 4 x 4 mm at (70, 42) of the page.
        rOut.SetFillColor(aBlue);
        rOut.DrawRect(tools::Rectangle(Point(2000, 200), Size(400, 400)));
        // 800 x 800 units at (3600, 1000) cover 8 x 8 mm at (86, 50); the group
        // ends at x = 90 and the clip of the page at y = 54.
        rOut.SetFillColor(aGreen);
        rOut.DrawRect(tools::Rectangle(Point(3600, 1000), Size(800, 800)));
        // 1400 x 400 units at (500, 1200) cover 14 x 4 mm at (55, 52); the clip
        // of the page cuts the lower 2 mm away.
        rOut.SetFillColor(aYellow);
        rOut.DrawRect(tools::Rectangle(Point(500, 1200), Size(1400, 400)));
        rOut.Pop();
        // After the pop the mapping of the group is back: 4 x 4 mm at (60, 42).
        rOut.SetFillColor(aMagenta);
        rOut.DrawRect(tools::Rectangle(Point(1500, 2100), Size(200, 200)));
    });

    // The clip of the page covers (40, 40) to (90, 54) mm: it cuts the group at
    // the bottom and keeps its top left corner, which is the origin of the
    // buffer the group is replayed on.
    const tools::Rectangle aPageClip(Point(4000, 4000), Size(5000, 1400));
    GDIMetaFile aPage = pageWithGroup(aContent, aTarget, uniformMask(128), &aPageClip);

    std::vector<filter::ofd::Package::Warning> aWarnings;
    const std::string aPageXml = mapPage(aPage, &aWarnings);

    CPPUNIT_ASSERT_EQUAL(size_t(5), countOf(aPageXml, "<ofd:PathObject"));
    CPPUNIT_ASSERT(aPageXml.find("<ofd:ImageObject") == std::string::npos);
    CPPUNIT_ASSERT_EQUAL(size_t(5), countOf(aPageXml, "Alpha=\"127\""));
    CPPUNIT_ASSERT(aPageXml.find("Boundary=\"52 42 4 4\"") != std::string::npos);
    // The object after the switch keeps the position of the group but not its
    // scale.
    CPPUNIT_ASSERT(aPageXml.find("Boundary=\"70 42 4 4\"") != std::string::npos);
    // The two objects that reach beyond a clip keep their full geometry and are
    // clipped: the buffer of the group and the clip of the page are intersected,
    // so both objects carry two clip areas.
    CPPUNIT_ASSERT(aPageXml.find("Boundary=\"86 50 8 8\"") != std::string::npos);
    CPPUNIT_ASSERT(aPageXml.find("Boundary=\"55 52 14 4\"") != std::string::npos);
    CPPUNIT_ASSERT_EQUAL(size_t(4), countOf(aPageXml, "<ofd:Clip>"));
    CPPUNIT_ASSERT(aPageXml.find("Boundary=\"60 42 4 4\"") != std::string::npos);
    CPPUNIT_ASSERT(aWarnings.empty());

    // VCL paints only the part of the two clipped objects that is inside the
    // buffer of the group and inside the clip of the page.
    const Replay aReplay = replayPage(aPage, Size(210, 297));
    CPPUNIT_ASSERT(aReplay.bitmap.HasAlpha());
    const std::vector<tools::Rectangle> aBoxes
        = colorBoxes(aReplay, { showsRed, showsBlue, showsGreen, showsYellow, showsMagenta });
    checkBoxNear(aBoxes[0], aReplay.pixelsPerMM, 52, 42, 4, 4, "object before the map mode");
    checkBoxNear(aBoxes[1], aReplay.pixelsPerMM, 70, 42, 4, 4, "object after the map mode");
    checkBoxNear(aBoxes[2], aReplay.pixelsPerMM, 86, 50, 4, 4, "object at the corner of the group");
    checkBoxNear(aBoxes[3], aReplay.pixelsPerMM, 55, 52, 14, 2, "object at the clip of the page");
    checkBoxNear(aBoxes[4], aReplay.pixelsPerMM, 60, 42, 4, 4, "object after the pop");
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
