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

#include <tools/fract.hxx>
#include <tools/mapunit.hxx>
#include <tools/stream.hxx>
#include <unotools/tempfile.hxx>
#include <vcl/alpha.hxx>
#include <vcl/bitmap.hxx>
#include <vcl/BitmapReadAccess.hxx>
#include <vcl/BitmapWriteAccess.hxx>
#include <vcl/filter/PngImageReader.hxx>
#include <vcl/gdimtf.hxx>
#include <vcl/outdev.hxx>
#include <vcl/region.hxx>
#include <vcl/vclptr.hxx>
#include <vcl/virdev.hxx>

#include <test/bootstrapfixture.hxx>

#include <cppunit/extensions/HelperMacros.h>

#include <array>
#include <cmath>
#include <cstdlib>
#include <functional>
#include <sstream>
#include <string>
#include <vector>

using namespace css;

namespace
{
std::string storePage(const GDIMetaFile& rPage, sal_Int32 nDPI = 0)
{
    utl::TempFileNamed aTarget;
    aTarget.EnableKillingFile();

    filter::ofd::Package aPackage;
    aPackage.startPage(100.0, 100.0);
    filter::ofd::MetaFileMapper aMapper(aPackage, 0, 100.0, 100.0, nDPI, nDPI);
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

/** One <ofd:ImageObject> of the page content. */
struct ImageObject
{
    double x = 0.0;
    double y = 0.0;
    double width = 0.0;
    double height = 0.0;
    std::array<double, 6> ctm{ 1.0, 0.0, 0.0, 1.0, 0.0, 0.0 };
    sal_Int32 resourceId = 0;
    /// Whether the object carries a <ofd:Clips> area.
    bool clipped = false;
};

std::string attribute(const std::string& rTag, std::string_view rName)
{
    const std::string aKey = " " + std::string(rName) + "=\"";
    const size_t nStart = rTag.find(aKey);
    if (nStart == std::string::npos)
        return {};
    const size_t nValue = nStart + aKey.size();
    const size_t nEnd = rTag.find('"', nValue);
    if (nEnd == std::string::npos)
        return {};
    return rTag.substr(nValue, nEnd - nValue);
}

std::vector<double> numbers(const std::string& rText)
{
    std::vector<double> aValues;
    std::string aCurrent;
    for (const char c : rText)
    {
        if (c == ' ' || c == '\t' || c == '\n')
        {
            if (!aCurrent.empty())
            {
                aValues.push_back(std::strtod(aCurrent.c_str(), nullptr));
                aCurrent.clear();
            }
        }
        else
            aCurrent += c;
    }
    if (!aCurrent.empty())
        aValues.push_back(std::strtod(aCurrent.c_str(), nullptr));
    return aValues;
}

/// Every image object of the page content, in the order the mapper wrote them.
std::vector<ImageObject> imageObjects(const std::string& rPackage)
{
    const std::string aContent = ofdtest::readPage(rPackage, 0);
    std::vector<ImageObject> aObjects;
    size_t nPos = 0;
    while ((nPos = aContent.find("<ofd:ImageObject ", nPos)) != std::string::npos)
    {
        const size_t nTagEnd = aContent.find('>', nPos);
        if (nTagEnd == std::string::npos)
            break;
        const std::string aTag = aContent.substr(nPos, nTagEnd - nPos);
        ImageObject aObject;
        const std::vector<double> aBoundary = numbers(attribute(aTag, "Boundary"));
        if (aBoundary.size() == 4)
        {
            aObject.x = aBoundary[0];
            aObject.y = aBoundary[1];
            aObject.width = aBoundary[2];
            aObject.height = aBoundary[3];
        }
        const std::vector<double> aCtm = numbers(attribute(aTag, "CTM"));
        if (aCtm.size() == 6)
            std::copy(aCtm.begin(), aCtm.end(), aObject.ctm.begin());
        aObject.resourceId = std::atoi(attribute(aTag, "ResourceID").c_str());
        const size_t nObjectEnd = aContent.find("</ofd:ImageObject>", nTagEnd);
        if (nObjectEnd != std::string::npos)
            aObject.clipped = aContent.find("<ofd:Clips>", nTagEnd) < nObjectEnd;
        aObjects.push_back(aObject);
        nPos = nTagEnd;
    }
    return aObjects;
}

/// Package entry of an image resource; empty when the resource id is unknown.
std::string resourceEntry(const std::string& rPackage, sal_Int32 nResourceId)
{
    std::string aRes;
    if (!ofdtest::readEntry(rPackage, "Doc_0/DocumentRes.xml", aRes))
        return {};
    const size_t nStart = aRes.find("<ofd:MultiMedia ID=\"" + std::to_string(nResourceId) + "\"");
    if (nStart == std::string::npos)
        return {};
    const size_t nEnd = aRes.find("</ofd:MultiMedia>", nStart);
    if (nEnd == std::string::npos)
        return {};
    const std::string aBlock = aRes.substr(nStart, nEnd - nStart);
    const std::string aOpen = "<ofd:MediaFile>";
    const size_t nFile = aBlock.find(aOpen);
    if (nFile == std::string::npos)
        return {};
    const size_t nFileEnd = aBlock.find("</ofd:MediaFile>", nFile);
    if (nFileEnd == std::string::npos)
        return {};
    return "Doc_0/" + aBlock.substr(nFile + aOpen.size(), nFileEnd - nFile - aOpen.size());
}

Bitmap imageResource(const std::string& rPackage, sal_Int32 nResourceId)
{
    const std::string aEntry = resourceEntry(rPackage, nResourceId);
    if (aEntry.empty())
        return Bitmap();
    std::string aPng;
    if (!ofdtest::readEntry(rPackage, aEntry, aPng))
        return Bitmap();
    SvMemoryStream aStream(aPng.data(), aPng.size(), StreamMode::READ);
    vcl::PngImageReader aReader(aStream);
    return aReader.read();
}

/// Eight distinguishable colours, so that a crop and a flip are visible in the
/// resource itself.
Color stripColor(tools::Long nIndex)
{
    static const Color aColors[] = { Color(255, 0, 0),   Color(0, 255, 0),   Color(0, 0, 255),
                                     Color(255, 255, 0), Color(0, 255, 255), Color(255, 0, 255),
                                     Color(255, 255, 255), Color(0, 0, 0) };
    return aColors[nIndex % 8];
}

/** Eight columns with distinguishable colours (four rows, because the mapper
    only crops bitmaps that are larger than one pixel in both directions). */
Bitmap stripBitmap()
{
    Bitmap aBitmap(Size(8, 4), vcl::PixelFormat::N32_BPP);
    {
        BitmapScopedWriteAccess aAccess(aBitmap);
        for (tools::Long y = 0; y < 4; ++y)
            for (tools::Long x = 0; x < 8; ++x)
                aAccess->SetPixel(y, x, stripColor(x));
    }
    return aBitmap;
}

/// The same eight colours in a column.
Bitmap verticalStripBitmap()
{
    Bitmap aBitmap(Size(4, 8), vcl::PixelFormat::N32_BPP);
    {
        BitmapScopedWriteAccess aAccess(aBitmap);
        for (tools::Long y = 0; y < 8; ++y)
            for (tools::Long x = 0; x < 4; ++x)
                aAccess->SetPixel(y, x, stripColor(y));
    }
    return aBitmap;
}

/// Four quadrants: red, green, blue and yellow.
Bitmap tileBitmap()
{
    Bitmap aBitmap(Size(4, 4), vcl::PixelFormat::N24_BPP);
    {
        BitmapScopedWriteAccess aAccess(aBitmap);
        for (tools::Long y = 0; y < 4; ++y)
            for (tools::Long x = 0; x < 4; ++x)
                aAccess->SetPixel(y, x,
                                  (y < 2) ? (x < 2 ? Color(200, 0, 0) : Color(0, 160, 0))
                                          : (x < 2 ? Color(0, 0, 200) : Color(220, 180, 0)));
    }
    return aBitmap;
}

/** Four quadrants in a 2:1 bitmap, the aspect ratio of the destination box of
    the rotation tests (VCL resamples a rotated bitmap whose aspect ratio does
    not match its box instead of only rotating it). */
Bitmap wideTileBitmap()
{
    Bitmap aBitmap(Size(8, 4), vcl::PixelFormat::N24_BPP);
    {
        BitmapScopedWriteAccess aAccess(aBitmap);
        for (tools::Long y = 0; y < 4; ++y)
            for (tools::Long x = 0; x < 8; ++x)
                aAccess->SetPixel(y, x,
                                  (y < 2) ? (x < 4 ? Color(200, 0, 0) : Color(0, 160, 0))
                                          : (x < 4 ? Color(0, 0, 200) : Color(220, 180, 0)));
    }
    return aBitmap;
}

/** Left half opaque red, right half blue with two levels of transparency. */
Bitmap alphaBitmap()
{
    Bitmap aColors(Size(4, 4), vcl::PixelFormat::N24_BPP);
    {
        BitmapScopedWriteAccess aAccess(aColors);
        for (tools::Long y = 0; y < 4; ++y)
            for (tools::Long x = 0; x < 4; ++x)
                aAccess->SetPixel(y, x, x < 2 ? Color(255, 0, 0) : Color(0, 0, 255));
    }
    AlphaMask aMask(Size(4, 4));
    {
        BitmapScopedWriteAccess aAccess(aMask);
        for (tools::Long y = 0; y < 4; ++y)
        {
            aAccess->SetPixel(y, 0, BitmapColor(sal_uInt8(255)));
            aAccess->SetPixel(y, 1, BitmapColor(sal_uInt8(255)));
            aAccess->SetPixel(y, 2, BitmapColor(sal_uInt8(96)));
            aAccess->SetPixel(y, 3, BitmapColor(sal_uInt8(160)));
        }
    }
    return Bitmap(aColors, aMask);
}

/** Eight columns of colour with a per-column alpha channel, so a crop can be
    checked against the alpha of the column that stays visible. */
Bitmap alphaStripBitmap()
{
    Bitmap aColors(Size(8, 4), vcl::PixelFormat::N24_BPP);
    {
        BitmapScopedWriteAccess aAccess(aColors);
        for (tools::Long y = 0; y < 4; ++y)
            for (tools::Long x = 0; x < 8; ++x)
                aAccess->SetPixel(y, x, stripColor(x));
    }
    AlphaMask aMask(Size(8, 4));
    {
        BitmapScopedWriteAccess aAccess(aMask);
        for (tools::Long y = 0; y < 4; ++y)
        {
            aAccess->SetPixel(y, 0, BitmapColor(sal_uInt8(96)));
            for (tools::Long x = 1; x < 7; ++x)
                aAccess->SetPixel(y, x, BitmapColor(sal_uInt8(255)));
            aAccess->SetPixel(y, 7, BitmapColor(sal_uInt8(160)));
        }
    }
    return Bitmap(aColors, aMask);
}

void checkPixel(Bitmap aBitmap, tools::Long nX, tools::Long nY, const Color& rExpected, int nLine,
                const char* pWhat)
{
    BitmapScopedReadAccess aAccess(aBitmap);
    const Color aActual = aAccess->GetPixel(nY, nX);
    if (std::abs(aActual.GetRed() - rExpected.GetRed()) <= 2
        && std::abs(aActual.GetGreen() - rExpected.GetGreen()) <= 2
        && std::abs(aActual.GetBlue() - rExpected.GetBlue()) <= 2)
        return;
    std::ostringstream aText;
    aText << "pixel " << nX << "," << nY << " is " << int(aActual.GetRed()) << " "
          << int(aActual.GetGreen()) << " " << int(aActual.GetBlue()) << ", expected "
          << int(rExpected.GetRed()) << " " << int(rExpected.GetGreen()) << " "
          << int(rExpected.GetBlue()) << " (" << pWhat << ")";
    CppUnit::Asserter::fail(CppUnit::Message(aText.str()), CppUnit::SourceLine(__FILE__, nLine));
}

#define CHECK_PIXEL(bmp, x, y, expected) checkPixel((bmp), (x), (y), (expected), __LINE__, #expected)

GDIMetaFile recordPage(const std::function<void(VirtualDevice&)>& rDraw,
                       const MapMode& rMapMode = MapMode(MapUnit::Map100thMM),
                       sal_Int32 nDPI = 0)
{
    ScopedVclPtrInstance<VirtualDevice> aDevice;
    aDevice->SetOutputSizePixel(Size(400, 400));
    if (nDPI > 0)
        aDevice->SetReferenceDevice(nDPI, nDPI);

    GDIMetaFile aPage;
    aPage.Record(aDevice.get());
    aDevice->Push();
    aDevice->SetMapMode(rMapMode);
    rDraw(*aDevice);
    aDevice->Pop();
    aPage.Stop();
    return aPage;
}

/** Stores one page and returns its single image object. */
ImageObject singleImage(const std::string& rPackage)
{
    const std::vector<ImageObject> aObjects = imageObjects(rPackage);
    CPPUNIT_ASSERT_EQUAL(size_t(1), aObjects.size());
    return aObjects.front();
}

void checkBoundary(const ImageObject& rObject, double nX, double nY, double nWidth, double nHeight,
                   int nLine, double nTolerance = 0.005)
{
    if (std::abs(rObject.x - nX) < nTolerance && std::abs(rObject.y - nY) < nTolerance
        && std::abs(rObject.width - nWidth) < nTolerance
        && std::abs(rObject.height - nHeight) < nTolerance)
        return;
    std::ostringstream aText;
    aText << "boundary " << rObject.x << " " << rObject.y << " " << rObject.width << " "
          << rObject.height << ", expected " << nX << " " << nY << " " << nWidth << " " << nHeight;
    CppUnit::Asserter::fail(CppUnit::Message(aText.str()), CppUnit::SourceLine(__FILE__, nLine));
}

#define CHECK_BOUNDARY(object, x, y, width, height) \
    checkBoundary((object), (x), (y), (width), (height), __LINE__)

/** Boundary of an object that a clip region cut.

    vcl::Region keeps the inclusive right and bottom edge of the rectangle it
    was built from, so a clip edge converts one logical unit (0.01 mm at
    1/100 mm) short; the tolerance of this check covers that, but not a wrong
    box. */
#define CHECK_CLIPPED_BOUNDARY(object, x, y, width, height) \
    checkBoundary((object), (x), (y), (width), (height), __LINE__, 0.015)

void checkCtm(const ImageObject& rObject, double nA, double nB, double nC, double nD, int nLine,
              double nTolerance = 1e-3)
{
    if (std::abs(rObject.ctm[0] - nA) < nTolerance && std::abs(rObject.ctm[1] - nB) < nTolerance
        && std::abs(rObject.ctm[2] - nC) < nTolerance && std::abs(rObject.ctm[3] - nD) < nTolerance
        && std::abs(rObject.ctm[4]) < nTolerance && std::abs(rObject.ctm[5]) < nTolerance)
        return;
    std::ostringstream aText;
    aText << "CTM " << rObject.ctm[0] << " " << rObject.ctm[1] << " " << rObject.ctm[2] << " "
          << rObject.ctm[3] << " " << rObject.ctm[4] << " " << rObject.ctm[5] << ", expected " << nA
          << " " << nB << " " << nC << " " << nD << " 0 0";
    CppUnit::Asserter::fail(CppUnit::Message(aText.str()), CppUnit::SourceLine(__FILE__, nLine));
}

#define CHECK_CTM(object, a, b, c, d) checkCtm((object), (a), (b), (c), (d), __LINE__)
/// The CTM of a clipped object has the same 1/100 mm clip edge tolerance.
#define CHECK_CLIPPED_CTM(object, a, b, c, d) \
    checkCtm((object), (a), (b), (c), (d), __LINE__, 0.015)

void checkResourceSize(Bitmap aBitmap, tools::Long nWidth, tools::Long nHeight, int nLine)
{
    if (aBitmap.GetSizePixel() == Size(nWidth, nHeight))
        return;
    std::ostringstream aText;
    aText << "resource size " << aBitmap.GetSizePixel().Width() << "x"
          << aBitmap.GetSizePixel().Height() << ", expected " << nWidth << "x" << nHeight;
    CppUnit::Asserter::fail(CppUnit::Message(aText.str()), CppUnit::SourceLine(__FILE__, nLine));
}

#define CHECK_RESOURCE_SIZE(bmp, width, height) \
    checkResourceSize((bmp), (width), (height), __LINE__)

/// Quarter turn used by the rotation tests (radians).
constexpr double constQuarterTurn = 1.5707963267948966;

class ImageMappingTest : public test::BootstrapFixture
{
public:
    void testUnmirroredBitmap();
    void testMirroredBitmap();
    void testMirroredVerticalBitmap();
    void testMirroredBothBitmap();
    void testMirroredClippedBitmap();
    void testClippedBitmap();
    void testMirroredClippedFraction();
    void testScalePartBitmap();
    void testScalePartNegativeDest();
    void testScalePartNegativeDestVertical();
    void testScalePartSourceOutsideBitmap();
    void testScalePartNegativeDestSourceOutsideBitmap();
    void testScalePartSourceOutsideAtRecordingDpi();
    void testScalePartSourceOutsideMirroredAtRecordingDpi();
    void testScalePartOtherAxisOutsideAtRecordingDpi();
    void testScalePartAlphaSourceOutsideAtRecordingDpi();
    void testBitmapWithMapModeOrigin();
    void testRotatedBitmap();
    void testRotatedClippedBitmap();
    void testAlphaBitmapMirrored();

    CPPUNIT_TEST_SUITE(ImageMappingTest);
    CPPUNIT_TEST(testUnmirroredBitmap);
    CPPUNIT_TEST(testMirroredBitmap);
    CPPUNIT_TEST(testMirroredVerticalBitmap);
    CPPUNIT_TEST(testMirroredBothBitmap);
    CPPUNIT_TEST(testMirroredClippedBitmap);
    CPPUNIT_TEST(testClippedBitmap);
    CPPUNIT_TEST(testMirroredClippedFraction);
    CPPUNIT_TEST(testScalePartBitmap);
    CPPUNIT_TEST(testScalePartNegativeDest);
    CPPUNIT_TEST(testScalePartNegativeDestVertical);
    CPPUNIT_TEST(testScalePartSourceOutsideBitmap);
    CPPUNIT_TEST(testScalePartNegativeDestSourceOutsideBitmap);
    CPPUNIT_TEST(testScalePartSourceOutsideAtRecordingDpi);
    CPPUNIT_TEST(testScalePartSourceOutsideMirroredAtRecordingDpi);
    CPPUNIT_TEST(testScalePartOtherAxisOutsideAtRecordingDpi);
    CPPUNIT_TEST(testScalePartAlphaSourceOutsideAtRecordingDpi);
    CPPUNIT_TEST(testBitmapWithMapModeOrigin);
    CPPUNIT_TEST(testRotatedBitmap);
    CPPUNIT_TEST(testRotatedClippedBitmap);
    CPPUNIT_TEST(testAlphaBitmapMirrored);
    CPPUNIT_TEST_SUITE_END();
};

/** An unmirrored BMPSCALE action fills the recorded box and keeps the pixels
    in order; this is the reference for the mirrored cases. */
void ImageMappingTest::testUnmirroredBitmap()
{
    const std::string aPackage = storePage(recordPage([&](VirtualDevice& rDevice) {
        rDevice.DrawBitmap(Point(5000, 2000), Size(2000, 1000), stripBitmap());
    }));
    CPPUNIT_ASSERT(!aPackage.empty());

    const ImageObject aObject = singleImage(aPackage);
    CHECK_BOUNDARY(aObject, 50.0, 20.0, 20.0, 10.0);
    CHECK_CTM(aObject, 20.0, 0.0, 0.0, 10.0);
    CPPUNIT_ASSERT(!aObject.clipped);

    Bitmap aResource = imageResource(aPackage, aObject.resourceId);
    CHECK_RESOURCE_SIZE(aResource, 8, 4);
    CHECK_PIXEL(aResource, 0, 0, stripColor(0));
    CHECK_PIXEL(aResource, 7, 0, stripColor(7));
}

/** Impress records a picture flipped with a horizontal transform as a bitmap
    action with a negative destination width.  OFD has no negative CTM here, so
    the mapper mirrors the resource and keeps the box of the recording. */
void ImageMappingTest::testMirroredBitmap()
{
    const std::string aPackage = storePage(recordPage([&](VirtualDevice& rDevice) {
        rDevice.DrawBitmap(Point(5000, 2000), Size(-2000, 1000), stripBitmap());
    }));
    CPPUNIT_ASSERT(!aPackage.empty());

    const ImageObject aObject = singleImage(aPackage);
    CHECK_BOUNDARY(aObject, 30.0, 20.0, 20.0, 10.0);
    CHECK_CTM(aObject, 20.0, 0.0, 0.0, 10.0);

    Bitmap aResource = imageResource(aPackage, aObject.resourceId);
    CHECK_RESOURCE_SIZE(aResource, 8, 4);
    CHECK_PIXEL(aResource, 0, 0, stripColor(7));
    CHECK_PIXEL(aResource, 7, 0, stripColor(0));
}

void ImageMappingTest::testMirroredVerticalBitmap()
{
    const std::string aPackage = storePage(recordPage([&](VirtualDevice& rDevice) {
        rDevice.DrawBitmap(Point(5000, 4000), Size(2000, -1000), verticalStripBitmap());
    }));
    CPPUNIT_ASSERT(!aPackage.empty());

    const ImageObject aObject = singleImage(aPackage);
    CHECK_BOUNDARY(aObject, 50.0, 30.0, 20.0, 10.0);
    CHECK_CTM(aObject, 20.0, 0.0, 0.0, 10.0);

    Bitmap aResource = imageResource(aPackage, aObject.resourceId);
    CHECK_RESOURCE_SIZE(aResource, 4, 8);
    CHECK_PIXEL(aResource, 0, 0, stripColor(7));
    CHECK_PIXEL(aResource, 0, 7, stripColor(0));
}

void ImageMappingTest::testMirroredBothBitmap()
{
    const std::string aPackage = storePage(recordPage([&](VirtualDevice& rDevice) {
        rDevice.DrawBitmap(Point(5000, 4000), Size(-2000, -1000), tileBitmap());
    }));
    CPPUNIT_ASSERT(!aPackage.empty());

    const ImageObject aObject = singleImage(aPackage);
    CHECK_BOUNDARY(aObject, 30.0, 30.0, 20.0, 10.0);
    CHECK_CTM(aObject, 20.0, 0.0, 0.0, 10.0);

    Bitmap aResource = imageResource(aPackage, aObject.resourceId);
    CHECK_RESOURCE_SIZE(aResource, 4, 4);
    // The red quadrant of the source was the top left one.
    CHECK_PIXEL(aResource, 3, 3, Color(200, 0, 0));
    CHECK_PIXEL(aResource, 0, 0, Color(220, 180, 0));
}

/** A mirrored picture cut by a clip region: the visible part of the box shows
    the part of the picture that the mirror moves into it, and the object is
    bounded by the clip. */
void ImageMappingTest::testMirroredClippedBitmap()
{
    const std::string aPackage = storePage(recordPage([&](VirtualDevice& rDevice) {
        rDevice.SetClipRegion(vcl::Region(tools::Rectangle(Point(3000, 2000), Size(1000, 1000))));
        rDevice.DrawBitmap(Point(5000, 2000), Size(-2000, 1000), stripBitmap());
    }));
    CPPUNIT_ASSERT(!aPackage.empty());

    const ImageObject aObject = singleImage(aPackage);
    // Only the left quarter of the mirrored box [30,50] stays visible.
    CHECK_CLIPPED_BOUNDARY(aObject, 30.0, 20.0, 10.0, 10.0);
    CHECK_CLIPPED_CTM(aObject, 10.0, 0.0, 0.0, 10.0);

    Bitmap aResource = imageResource(aPackage, aObject.resourceId);
    // The visible left quarter of a mirrored picture is the right quarter of
    // the resource, mirrored: the four rightmost columns, reversed.
    CHECK_RESOURCE_SIZE(aResource, 4, 4);
    CHECK_PIXEL(aResource, 0, 0, stripColor(7));
    CHECK_PIXEL(aResource, 1, 0, stripColor(6));
    CHECK_PIXEL(aResource, 2, 0, stripColor(5));
    CHECK_PIXEL(aResource, 3, 0, stripColor(4));
}

/** The same clip on an unmirrored picture, to keep the two crop directions
    apart. */
void ImageMappingTest::testClippedBitmap()
{
    const std::string aPackage = storePage(recordPage([&](VirtualDevice& rDevice) {
        rDevice.SetClipRegion(vcl::Region(tools::Rectangle(Point(5000, 2000), Size(1000, 1000))));
        rDevice.DrawBitmap(Point(5000, 2000), Size(2000, 1000), stripBitmap());
    }));
    CPPUNIT_ASSERT(!aPackage.empty());

    const ImageObject aObject = singleImage(aPackage);
    CHECK_CLIPPED_BOUNDARY(aObject, 50.0, 20.0, 10.0, 10.0);
    CHECK_CLIPPED_CTM(aObject, 10.0, 0.0, 0.0, 10.0);

    Bitmap aResource = imageResource(aPackage, aObject.resourceId);
    CHECK_RESOURCE_SIZE(aResource, 4, 4);
    CHECK_PIXEL(aResource, 0, 0, stripColor(0));
    CHECK_PIXEL(aResource, 3, 0, stripColor(3));
}

/** A crop that does not fall on a pixel boundary: a mirrored picture must take
    the columns of the mirrored side, not the visible side of the record. */
void ImageMappingTest::testMirroredClippedFraction()
{
    const std::string aPackage = storePage(recordPage([&](VirtualDevice& rDevice) {
        // The clip keeps 3/8 of the mirrored box [30,50] x [20,30].
        rDevice.SetClipRegion(vcl::Region(tools::Rectangle(Point(3000, 2000), Size(750, 1000))));
        rDevice.DrawBitmap(Point(5000, 2000), Size(-2000, 1000), stripBitmap());
    }));
    CPPUNIT_ASSERT(!aPackage.empty());

    const ImageObject aObject = singleImage(aPackage);
    CHECK_CLIPPED_BOUNDARY(aObject, 30.0, 20.0, 7.5, 10.0);
    CHECK_CLIPPED_CTM(aObject, 7.5, 0.0, 0.0, 10.0);

    Bitmap aResource = imageResource(aPackage, aObject.resourceId);
    // 3/8 of the visible (left) side of a mirrored picture is the rightmost
    // 3/8 of the resource, mirrored: columns 5, 6 and 7 reversed.
    CHECK_RESOURCE_SIZE(aResource, 3, 4);
    CHECK_PIXEL(aResource, 0, 0, stripColor(7));
    CHECK_PIXEL(aResource, 1, 0, stripColor(6));
    CHECK_PIXEL(aResource, 2, 0, stripColor(5));
}

/** A BMPSCALEPART action carries the source rectangle in bitmap pixels. */
void ImageMappingTest::testScalePartBitmap()
{
    const std::string aPackage = storePage(recordPage([&](VirtualDevice& rDevice) {
        rDevice.DrawBitmap(Point(5000, 2000), Size(2000, 1000), Point(2, 0), Size(4, 1),
                           stripBitmap());
    }));
    CPPUNIT_ASSERT(!aPackage.empty());

    const ImageObject aObject = singleImage(aPackage);
    CHECK_BOUNDARY(aObject, 50.0, 20.0, 20.0, 10.0);
    CHECK_CTM(aObject, 20.0, 0.0, 0.0, 10.0);

    Bitmap aResource = imageResource(aPackage, aObject.resourceId);
    CHECK_RESOURCE_SIZE(aResource, 4, 1);
    CHECK_PIXEL(aResource, 0, 0, stripColor(2));
    CHECK_PIXEL(aResource, 3, 0, stripColor(5));
}

/** A BMPSCALEPART action with a negative destination width mirrors the source
    part into the recorded box. */
void ImageMappingTest::testScalePartNegativeDest()
{
    const std::string aPackage = storePage(recordPage([&](VirtualDevice& rDevice) {
        rDevice.DrawBitmap(Point(5000, 2000), Size(-2000, 1000), Point(2, 0), Size(4, 1),
                           stripBitmap());
    }));
    CPPUNIT_ASSERT(!aPackage.empty());

    const ImageObject aObject = singleImage(aPackage);
    CHECK_BOUNDARY(aObject, 30.0, 20.0, 20.0, 10.0);
    CHECK_CTM(aObject, 20.0, 0.0, 0.0, 10.0);

    Bitmap aResource = imageResource(aPackage, aObject.resourceId);
    CHECK_RESOURCE_SIZE(aResource, 4, 1);
    CHECK_PIXEL(aResource, 0, 0, stripColor(5));
    CHECK_PIXEL(aResource, 3, 0, stripColor(2));
}

void ImageMappingTest::testScalePartNegativeDestVertical()
{
    const std::string aPackage = storePage(recordPage([&](VirtualDevice& rDevice) {
        rDevice.DrawBitmap(Point(5000, 4000), Size(2000, -1000), Point(0, 2), Size(1, 4),
                           verticalStripBitmap());
    }));
    CPPUNIT_ASSERT(!aPackage.empty());

    const ImageObject aObject = singleImage(aPackage);
    CHECK_BOUNDARY(aObject, 50.0, 30.0, 20.0, 10.0);
    CHECK_CTM(aObject, 20.0, 0.0, 0.0, 10.0);

    Bitmap aResource = imageResource(aPackage, aObject.resourceId);
    CHECK_RESOURCE_SIZE(aResource, 1, 4);
    CHECK_PIXEL(aResource, 0, 0, stripColor(5));
    CHECK_PIXEL(aResource, 0, 3, stripColor(2));
}

/** A module can shift the origin of the map mode to draw in page coordinates;
    Writer does that while it paints a picture.  The recorded point is then
    relative to that origin, and the box of the picture has to follow. */
void ImageMappingTest::testBitmapWithMapModeOrigin()
{
    MapMode aMapMode(MapUnit::Map100thMM);
    aMapMode.SetOrigin(Point(-500, -300));
    const std::string aPackage = storePage(recordPage(
        [&](VirtualDevice& rDevice) {
            rDevice.DrawBitmap(Point(5000, 2000), Size(-2000, 1000), stripBitmap());
        },
        aMapMode));
    CPPUNIT_ASSERT(!aPackage.empty());

    const ImageObject aObject = singleImage(aPackage);
    // The mirrored box is left of (5000-500, 2000-300) and 2000 x 1000 units.
    CHECK_BOUNDARY(aObject, 25.0, 17.0, 20.0, 10.0);
    CHECK_CTM(aObject, 20.0, 0.0, 0.0, 10.0);
}

/** A source rectangle that reaches beyond the bitmap: VCL clips the source and
    shrinks the destination with it (AdjustTwoRect()), so the visible pixels
    keep their place instead of being stretched over the whole destination. */
void ImageMappingTest::testScalePartSourceOutsideBitmap()
{
    const std::string aPackage = storePage(recordPage([&](VirtualDevice& rDevice) {
        // Two columns left of the bitmap and two right of it are missing.
        rDevice.DrawBitmap(Point(3000, 2000), Size(4000, 1000), Point(-2, 0), Size(12, 1),
                           stripBitmap());
    }));
    CPPUNIT_ASSERT(!aPackage.empty());

    const ImageObject aObject = singleImage(aPackage);
    // 2/12 of the destination on both sides are cut away.
    const double nVisible = 40.0 - 2.0 * 40.0 * 2.0 / 12.0;
    CHECK_BOUNDARY(aObject, 30.0 + 40.0 * 2.0 / 12.0, 20.0, nVisible, 10.0);
    CHECK_CTM(aObject, nVisible, 0.0, 0.0, 10.0);

    Bitmap aResource = imageResource(aPackage, aObject.resourceId);
    CHECK_RESOURCE_SIZE(aResource, 8, 1);
    CHECK_PIXEL(aResource, 0, 0, stripColor(0));
    CHECK_PIXEL(aResource, 7, 0, stripColor(7));
}

void ImageMappingTest::testScalePartNegativeDestSourceOutsideBitmap()
{
    const std::string aPackage = storePage(recordPage([&](VirtualDevice& rDevice) {
        rDevice.DrawBitmap(Point(7000, 2000), Size(-4000, 1000), Point(-2, 0), Size(12, 1),
                           stripBitmap());
    }));
    CPPUNIT_ASSERT(!aPackage.empty());

    const ImageObject aObject = singleImage(aPackage);
    const double nVisible = 40.0 - 2.0 * 40.0 * 2.0 / 12.0;
    CHECK_BOUNDARY(aObject, 30.0 + 40.0 * 2.0 / 12.0, 20.0, nVisible, 10.0);
    CHECK_CTM(aObject, nVisible, 0.0, 0.0, 10.0);

    Bitmap aResource = imageResource(aPackage, aObject.resourceId);
    CHECK_RESOURCE_SIZE(aResource, 8, 1);
    // Mirrored: the right edge of the box shows the first column.
    CHECK_PIXEL(aResource, 0, 0, stripColor(7));
    CHECK_PIXEL(aResource, 7, 0, stripColor(0));
}

/** The DPI of the recording device decides where a source rectangle that
    reaches beyond the bitmap stays visible.  VCL computes the destination box
    in whole device pixels with (dest - 1) / (src - 1), so a 2 px wide source
    at x = -1 keeps only its first column and that column lands on the last of
    the 100 destination pixels, not on half of the box.  Otherwise the rest of
    the action is identical to the BMPSCALEPART case above. */
void ImageMappingTest::testScalePartSourceOutsideAtRecordingDpi()
{
    constexpr sal_Int32 constDPI = 720;
    constexpr double constTargetMM = 3.53; // 353 units, 100 px at 720 dpi
    const std::string aPackage = storePage(
        recordPage(
            [&](VirtualDevice& rDevice) {
                rDevice.DrawBitmap(Point(5000, 2000), Size(353, 353), Point(-1, 0), Size(2, 4),
                                   stripBitmap());
            },
            MapMode(MapUnit::Map100thMM), constDPI),
        constDPI);
    CPPUNIT_ASSERT(!aPackage.empty());

    // VCL ground truth: the same call painted at the recording resolution.  The
    // source column outside the bitmap is discarded and the remaining column is
    // drawn on the last of the 100 destination pixels.
    {
        ScopedVclPtrInstance<VirtualDevice> aReference;
        aReference->SetReferenceDevice(constDPI, constDPI);
        aReference->SetOutputSizePixel(Size(1600, 1600));
        aReference->EnableOutput(true);
        aReference->SetMapMode(MapMode(MapUnit::Map100thMM));
        aReference->DrawBitmap(Point(5000, 2000), Size(353, 353), Point(-1, 0), Size(2, 4),
                               stripBitmap());
        // Read the device pixels, not page units.
        aReference->SetMapMode(MapMode(MapUnit::MapPixel));
        Bitmap aPainted = aReference->GetBitmap(Point(0, 0), Size(1600, 1600));
        CPPUNIT_ASSERT(!aPainted.IsEmpty());
        const tools::Long nDestX = basegfx::fround<tools::Long>(5000.0 * constDPI / 2540.0);
        const tools::Long nDestY = basegfx::fround<tools::Long>(2000.0 * constDPI / 2540.0);
        {
            BitmapScopedReadAccess aAccess(aPainted);
            const Color aUnpainted = aAccess->GetPixel(nDestY, nDestX);
            CPPUNIT_ASSERT(aUnpainted != stripColor(0));
        }
        CHECK_PIXEL(aPainted, nDestX + 99, nDestY, stripColor(0));
        CHECK_PIXEL(aPainted, nDestX + 99, nDestY + 99, stripColor(0));
    }

    const ImageObject aObject = singleImage(aPackage);
    CHECK_BOUNDARY(aObject, 50.0 + 0.99 * constTargetMM, 20.0, 0.01 * constTargetMM,
                   constTargetMM);
    CHECK_CTM(aObject, 0.01 * constTargetMM, 0.0, 0.0, constTargetMM);

    Bitmap aResource = imageResource(aPackage, aObject.resourceId);
    CHECK_RESOURCE_SIZE(aResource, 1, 4);
    CHECK_PIXEL(aResource, 0, 0, stripColor(0));
    CHECK_PIXEL(aResource, 0, 3, stripColor(0));
}

/** Mirrored destination with the same source: the visible column is the first
    one of the source, and it stays at the left edge of the expanded box.  The
    outer box must not lose the 1/100 mm that the old inclusive rectangle
    conversion dropped. */
void ImageMappingTest::testScalePartSourceOutsideMirroredAtRecordingDpi()
{
    constexpr sal_Int32 constDPI = 720;
    constexpr double constTargetMM = 3.53;
    const std::string aPackage = storePage(
        recordPage(
            [&](VirtualDevice& rDevice) {
                rDevice.DrawBitmap(Point(5000, 2000), Size(-353, 353), Point(-1, 0), Size(2, 4),
                                   stripBitmap());
            },
            MapMode(MapUnit::Map100thMM), constDPI),
        constDPI);
    CPPUNIT_ASSERT(!aPackage.empty());

    const ImageObject aObject = singleImage(aPackage);
    CHECK_BOUNDARY(aObject, 50.0 - constTargetMM, 20.0, 0.01 * constTargetMM, constTargetMM);
    CHECK_CTM(aObject, 0.01 * constTargetMM, 0.0, 0.0, constTargetMM);
    // The visible column sits at the left edge of the expanded box; the box
    // itself still ends at the recorded point without the former one-unit bias.
    CPPUNIT_ASSERT_DOUBLES_EQUAL(50.0 - constTargetMM + 0.01 * constTargetMM,
                                 aObject.x + aObject.width, 0.005);

    Bitmap aResource = imageResource(aPackage, aObject.resourceId);
    CHECK_RESOURCE_SIZE(aResource, 1, 4);
    CHECK_PIXEL(aResource, 0, 0, stripColor(0));
}

/** A source rectangle that reaches above the bitmap: the cropped row stays on
    the last destination row and the same (dest - 1) / (src - 1) factor shrinks
    the height to the one visible pixel. */
void ImageMappingTest::testScalePartOtherAxisOutsideAtRecordingDpi()
{
    constexpr sal_Int32 constDPI = 720;
    constexpr double constTargetMM = 3.53;
    const std::string aPackage = storePage(
        recordPage(
            [&](VirtualDevice& rDevice) {
                rDevice.DrawBitmap(Point(5000, 2000), Size(353, 353), Point(0, -1), Size(4, 2),
                                   verticalStripBitmap());
            },
            MapMode(MapUnit::Map100thMM), constDPI),
        constDPI);
    CPPUNIT_ASSERT(!aPackage.empty());

    const ImageObject aObject = singleImage(aPackage);
    CHECK_BOUNDARY(aObject, 50.0, 20.0 + 0.99 * constTargetMM, constTargetMM,
                   0.01 * constTargetMM);
    CHECK_CTM(aObject, constTargetMM, 0.0, 0.0, 0.01 * constTargetMM);

    Bitmap aResource = imageResource(aPackage, aObject.resourceId);
    CHECK_RESOURCE_SIZE(aResource, 4, 1);
    CHECK_PIXEL(aResource, 0, 0, stripColor(0));
    CHECK_PIXEL(aResource, 3, 0, stripColor(0));
}

/** The cropped column keeps its alpha channel; the source rectangle discards
    the opaque columns and leaves the first one with its 96/255 alpha. */
void ImageMappingTest::testScalePartAlphaSourceOutsideAtRecordingDpi()
{
    constexpr sal_Int32 constDPI = 720;
    constexpr double constTargetMM = 3.53;
    const std::string aPackage = storePage(
        recordPage(
            [&](VirtualDevice& rDevice) {
                rDevice.DrawBitmap(Point(5000, 2000), Size(353, 353), Point(-1, 0), Size(2, 4),
                                   alphaStripBitmap());
            },
            MapMode(MapUnit::Map100thMM), constDPI),
        constDPI);
    CPPUNIT_ASSERT(!aPackage.empty());

    const ImageObject aObject = singleImage(aPackage);
    CHECK_BOUNDARY(aObject, 50.0 + 0.99 * constTargetMM, 20.0, 0.01 * constTargetMM,
                   constTargetMM);

    Bitmap aResource = imageResource(aPackage, aObject.resourceId);
    CHECK_RESOURCE_SIZE(aResource, 1, 4);
    CPPUNIT_ASSERT(aResource.HasAlpha());
    CHECK_PIXEL(aResource, 0, 0, stripColor(0));
    AlphaMask aMask = aResource.CreateAlphaMask();
    CPPUNIT_ASSERT(!aMask.IsEmpty());
    BitmapScopedReadAccess aAccess(aMask.GetBitmap());
    CPPUNIT_ASSERT_EQUAL(sal_uInt8(96), aAccess->GetPixel(0, 0).GetBlue());
    CPPUNIT_ASSERT_EQUAL(sal_uInt8(96), aAccess->GetPixel(0, 3).GetBlue());
}

/** A rotated bitmap is not recorded as a rotation: VCL pre-rotates the pixels
    when it records a transformed bitmap (OutputDevice::DrawTransformedBitmapEx),
    so the action only carries the axis aligned box of the rotated picture.  The
    mapper keeps that bitmap and must not rotate the object a second time. */
void ImageMappingTest::testRotatedBitmap()
{
    const std::string aPackage = storePage(recordPage([&](VirtualDevice& rDevice) {
        basegfx::B2DHomMatrix aMatrix;
        aMatrix.translate(-0.5, -0.5);
        aMatrix.scale(2000.0, 1000.0);
        aMatrix.rotate(constQuarterTurn);
        aMatrix.translate(6000.0, 2500.0);
        rDevice.DrawTransformedBitmapEx(aMatrix, wideTileBitmap());
    }));
    CPPUNIT_ASSERT(!aPackage.empty());

    const ImageObject aObject = singleImage(aPackage);
    // The quarter turn swaps width and height of the box around the centre.
    CHECK_BOUNDARY(aObject, 55.0, 15.0, 10.0, 20.0);
    // OFD rotates the pixels, not the object.
    CHECK_CTM(aObject, 10.0, 0.0, 0.0, 20.0);

    Bitmap aResource = imageResource(aPackage, aObject.resourceId);
    CHECK_RESOURCE_SIZE(aResource, 4, 8);
    // The quarter turn maps the top left quadrant of the source to one of the
    // corners of the resource; the PDF export of the same transform shows where.
    CHECK_PIXEL(aResource, 0, 0, Color(0, 0, 200));
    CHECK_PIXEL(aResource, 3, 0, Color(200, 0, 0));
    CHECK_PIXEL(aResource, 0, 7, Color(220, 180, 0));
    CHECK_PIXEL(aResource, 3, 7, Color(0, 160, 0));
}

/** A rotated picture cut by a clip: the box shrinks to the clip and the
    resource is cropped through the same box, so the visible pixels stay where
    the rotation put them. */
void ImageMappingTest::testRotatedClippedBitmap()
{
    const std::string aPackage = storePage(recordPage([&](VirtualDevice& rDevice) {
        // Keep the left half of the rotated picture, whose box is
        // [55,65] x [15,35].
        rDevice.SetClipRegion(vcl::Region(tools::Rectangle(Point(0, 0), Size(6000, 4000))));
        basegfx::B2DHomMatrix aMatrix;
        aMatrix.translate(-0.5, -0.5);
        aMatrix.scale(2000.0, 1000.0);
        aMatrix.rotate(constQuarterTurn);
        aMatrix.translate(6000.0, 2500.0);
        rDevice.DrawTransformedBitmapEx(aMatrix, wideTileBitmap());
    }));
    CPPUNIT_ASSERT(!aPackage.empty());

    const ImageObject aObject = singleImage(aPackage);
    CHECK_CLIPPED_BOUNDARY(aObject, 55.0, 15.0, 5.0, 20.0);
    CHECK_CLIPPED_CTM(aObject, 5.0, 0.0, 0.0, 20.0);

    Bitmap aResource = imageResource(aPackage, aObject.resourceId);
    CHECK_RESOURCE_SIZE(aResource, 2, 8);
    // The quarter turn is clockwise, so the left half of the rotated picture is
    // the bottom half of the source.
    CHECK_PIXEL(aResource, 0, 0, Color(0, 0, 200));
    CHECK_PIXEL(aResource, 0, 7, Color(220, 180, 0));
}

/** Cropping and mirroring a bitmap with an alpha channel keeps the alpha. */
void ImageMappingTest::testAlphaBitmapMirrored()
{
    const std::string aPackage = storePage(recordPage([&](VirtualDevice& rDevice) {
        rDevice.SetClipRegion(vcl::Region(tools::Rectangle(Point(3000, 2000), Size(1000, 1000))));
        rDevice.DrawBitmap(Point(5000, 2000), Size(-2000, 1000), alphaBitmap());
    }));
    CPPUNIT_ASSERT(!aPackage.empty());

    const ImageObject aObject = singleImage(aPackage);
    CHECK_CLIPPED_BOUNDARY(aObject, 30.0, 20.0, 10.0, 10.0);

    Bitmap aResource = imageResource(aPackage, aObject.resourceId);
    CHECK_RESOURCE_SIZE(aResource, 2, 4);
    CPPUNIT_ASSERT(aResource.HasAlpha());
    // The left quarter of a mirrored picture shows the rightmost quarter of the
    // resource: the two blue columns, mirrored.
    CHECK_PIXEL(aResource, 0, 0, Color(0, 0, 255));
    CHECK_PIXEL(aResource, 1, 0, Color(0, 0, 255));

    AlphaMask aMask = aResource.CreateAlphaMask();
    CPPUNIT_ASSERT(!aMask.IsEmpty());
    BitmapScopedReadAccess aAccess(aMask.GetBitmap());
    // Column 3 of the source was the more opaque one and is the first column
    // after the mirror.
    CPPUNIT_ASSERT_EQUAL(sal_uInt8(160), aAccess->GetPixel(0, 0).GetBlue());
    CPPUNIT_ASSERT_EQUAL(sal_uInt8(160), aAccess->GetPixel(3, 0).GetBlue());
    CPPUNIT_ASSERT_EQUAL(sal_uInt8(96), aAccess->GetPixel(0, 1).GetBlue());
}

CPPUNIT_TEST_SUITE_REGISTRATION(ImageMappingTest);
}

/* vim:set shiftwidth=4 tabstop=4 expandtab: */
