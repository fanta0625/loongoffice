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
#include <vcl/bitmap.hxx>
#include <vcl/BitmapReadAccess.hxx>
#include <vcl/BitmapWriteAccess.hxx>
#include <vcl/filter/PngImageReader.hxx>
#include <vcl/gdimtf.hxx>
#include <vcl/outdev.hxx>
#include <vcl/vclptr.hxx>
#include <vcl/virdev.hxx>

#include <test/bootstrapfixture.hxx>

#include <cppunit/extensions/HelperMacros.h>

#include <string>

using namespace css;

namespace
{
std::string storePage(const GDIMetaFile& rPage)
{
    utl::TempFileNamed aTarget;
    aTarget.EnableKillingFile();

    filter::ofd::Package aPackage;
    aPackage.startPage(100.0, 100.0);
    filter::ofd::MetaFileMapper aMapper(aPackage, 0, 100.0, 100.0);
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

Bitmap redBlueBitmap()
{
    Bitmap aBitmap(Size(4, 1), vcl::PixelFormat::N32_BPP);
    {
        BitmapScopedWriteAccess aAccess(aBitmap);
        aAccess->SetPixel(0, 0, Color(255, 0, 0));
        aAccess->SetPixel(0, 1, Color(255, 0, 0));
        aAccess->SetPixel(0, 2, Color(0, 0, 255));
        aAccess->SetPixel(0, 3, Color(0, 0, 255));
    }
    return aBitmap;
}

/** Impress records a picture flipped with a horizontal transform as a bitmap
    action with a negative destination width.  OFD has no negative CTM here,
    so the mapper must mirror the resource instead of silently showing the
    unmirrored picture. */
GDIMetaFile mirroredPage()
{
    ScopedVclPtrInstance<VirtualDevice> aDevice;
    aDevice->SetOutputSizePixel(Size(400, 400));

    GDIMetaFile aPage;
    aPage.Record(aDevice.get());
    aDevice->Push();
    aDevice->SetMapMode(MapMode(MapUnit::Map100thMM));
    aDevice->DrawBitmap(Point(1000, 1000), Size(-2000, 1000), redBlueBitmap());
    aDevice->Pop();
    aPage.Stop();
    return aPage;
}

class ImageMappingTest : public test::BootstrapFixture
{
public:
    void testMirroredBitmap();
    void testUnmirroredBitmap();

    CPPUNIT_TEST_SUITE(ImageMappingTest);
    CPPUNIT_TEST(testMirroredBitmap);
    CPPUNIT_TEST(testUnmirroredBitmap);
    CPPUNIT_TEST_SUITE_END();
};

void ImageMappingTest::testMirroredBitmap()
{
    const std::string aPackage = storePage(mirroredPage());
    CPPUNIT_ASSERT(!aPackage.empty());

    std::string aPng;
    CPPUNIT_ASSERT(ofdtest::readEntry(aPackage, "Doc_0/Res/image_0.png", aPng));
    SvMemoryStream aStream(aPng.data(), aPng.size(), StreamMode::READ);
    vcl::PngImageReader aReader(aStream);
    Bitmap aBitmap = aReader.read();
    CPPUNIT_ASSERT(!aBitmap.IsEmpty());

    BitmapScopedReadAccess aAccess(aBitmap);
    CPPUNIT_ASSERT_EQUAL(Size(4, 1), aBitmap.GetSizePixel());
    const Color aLeft = aAccess->GetPixel(0, 0);
    const Color aRight = aAccess->GetPixel(0, 3);
    CPPUNIT_ASSERT(aLeft.GetBlue() > aLeft.GetRed());
    CPPUNIT_ASSERT(aRight.GetRed() > aRight.GetBlue());
}

void ImageMappingTest::testUnmirroredBitmap()
{
    ScopedVclPtrInstance<VirtualDevice> aDevice;
    aDevice->SetOutputSizePixel(Size(400, 400));

    GDIMetaFile aPage;
    aPage.Record(aDevice.get());
    aDevice->Push();
    aDevice->SetMapMode(MapMode(MapUnit::Map100thMM));
    aDevice->DrawBitmap(Point(1000, 1000), Size(2000, 1000), redBlueBitmap());
    aDevice->Pop();
    aPage.Stop();

    const std::string aPackage = storePage(aPage);
    CPPUNIT_ASSERT(!aPackage.empty());

    std::string aPng;
    CPPUNIT_ASSERT(ofdtest::readEntry(aPackage, "Doc_0/Res/image_0.png", aPng));
    SvMemoryStream aStream(aPng.data(), aPng.size(), StreamMode::READ);
    vcl::PngImageReader aReader(aStream);
    Bitmap aBitmap = aReader.read();
    CPPUNIT_ASSERT(!aBitmap.IsEmpty());

    BitmapScopedReadAccess aAccess(aBitmap);
    CPPUNIT_ASSERT_EQUAL(Size(4, 1), aBitmap.GetSizePixel());
    const Color aLeft = aAccess->GetPixel(0, 0);
    const Color aRight = aAccess->GetPixel(0, 3);
    CPPUNIT_ASSERT(aLeft.GetRed() > aLeft.GetBlue());
    CPPUNIT_ASSERT(aRight.GetBlue() > aRight.GetRed());
}

CPPUNIT_TEST_SUITE_REGISTRATION(ImageMappingTest);
}

/* vim:set shiftwidth=4 softtabstop=4 expandtab: */
