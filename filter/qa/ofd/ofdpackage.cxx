/* -*- Mode: C++; tab-width: 4; indent-tabs-mode: nil; c-basic-offset: 4 -*- */
/*
 * This file is part of the LibreOffice project.
 *
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 */

#include <filter/ofd/OfdPackage.hxx>

#include <osl/file.hxx>
#include <tools/stream.hxx>
#include <unotools/tempfile.hxx>

#include <cppunit/TestAssert.h>
#include <cppunit/extensions/HelperMacros.h>
#include <cppunit/plugin/TestPlugIn.h>
#include <cppunit/TestFixture.h>

#include <zlib.h>

#include <cstring>
#include <string>
#include <vector>

using namespace css;

namespace
{
bool readAll(const OUString& rURL, std::string& rContent)
{
    SvFileStream aStream(rURL, StreamMode::READ);
    if (!aStream.IsOpen())
        return false;
    const sal_uInt64 nSize = aStream.remainingSize();
    rContent.resize(nSize);
    return nSize == 0 || aStream.ReadBytes(rContent.data(), nSize) == nSize;
}

bool contains(const std::string& rContent, std::string_view rNeedle)
{
    return rContent.find(rNeedle) != std::string::npos;
}

sal_uInt16 read16(const std::string& rZip, size_t nPos)
{
    return sal_uInt16(sal_uInt8(rZip[nPos])) | (sal_uInt16(sal_uInt8(rZip[nPos + 1])) << 8);
}

sal_uInt32 read32(const std::string& rZip, size_t nPos)
{
    return sal_uInt32(read16(rZip, nPos)) | (sal_uInt32(read16(rZip, nPos + 2)) << 16);
}

std::string inflateRaw(std::string_view rData)
{
    z_stream aStream{};
    if (inflateInit2(&aStream, -MAX_WBITS) != Z_OK)
        return {};
    std::string aResult;
    aResult.resize(rData.size() * 4 + 1024);
    aStream.next_in = reinterpret_cast<Bytef*>(const_cast<char*>(rData.data()));
    aStream.avail_in = rData.size();
    for (;;)
    {
        aStream.next_out = reinterpret_cast<Bytef*>(aResult.data() + aStream.total_out);
        aStream.avail_out = aResult.size() - aStream.total_out;
        const int nStatus = inflate(&aStream, Z_NO_FLUSH);
        if (nStatus == Z_STREAM_END)
        {
            aResult.resize(aStream.total_out);
            break;
        }
        if (nStatus != Z_OK && nStatus != Z_BUF_ERROR)
        {
            aResult.clear();
            break;
        }
        if (aStream.avail_out == 0)
            aResult.resize(aResult.size() * 2);
        else if (nStatus == Z_BUF_ERROR)
            break;
    }
    inflateEnd(&aStream);
    return aResult;
}

/// Reads one entry of the written package (the writer stores or deflates them).
bool readEntry(const std::string& rZip, std::string_view rName, std::string& rContent)
{
    size_t nPos = 0;
    while ((nPos = rZip.find("PK\x03\x04", nPos)) != std::string::npos)
    {
        const sal_uInt16 nMethod = read16(rZip, nPos + 8);
        const sal_uInt32 nCompressed = read32(rZip, nPos + 18);
        const sal_uInt16 nNameLength = read16(rZip, nPos + 26);
        const sal_uInt16 nExtraLength = read16(rZip, nPos + 28);
        const std::string_view aName(rZip.data() + nPos + 30, nNameLength);
        const size_t nData = nPos + 30 + nNameLength + nExtraLength;
        if (aName == rName)
        {
            const std::string_view aStored(rZip.data() + nData, nCompressed);
            rContent = nMethod == 0 ? std::string(aStored) : inflateRaw(aStored);
            return !rContent.empty();
        }
        nPos = nData + nCompressed;
    }
    return false;
}
}

class OfdPackageTest : public CppUnit::TestFixture
{
public:

    void testPageGeometryAndResources();
    void testFailedStoreKeepsTarget();
    void testNamelessFontGetsFamily();

    CPPUNIT_TEST_SUITE(OfdPackageTest);
    CPPUNIT_TEST(testPageGeometryAndResources);
    CPPUNIT_TEST(testFailedStoreKeepsTarget);
    CPPUNIT_TEST(testNamelessFontGetsFamily);
    CPPUNIT_TEST_SUITE_END();
};

void OfdPackageTest::testPageGeometryAndResources()
{
    filter::ofd::Package aPackage;
    aPackage.setCreator(u"LoongOffice test"_ustr);

    // Two pages with different paper sizes, one text and one image each.
    for (int nPage = 0; nPage < 2; ++nPage)
    {
        const double nWidth = nPage ? 148.0 : 210.0;
        const double nHeight = nPage ? 210.0 : 297.0;
        aPackage.startPage(nWidth, nHeight);

        filter::ofd::TextObject aText;
        aText.placement.set(10.0, 20.0, 60.0, 26.0);
        aText.run.familyName = u"Liberation Serif"_ustr;
        aText.run.size = 3.5;
        filter::ofd::TextCode aCode;
        aCode.text = u"OFD"_ustr;
        aCode.x = 0.5;
        aCode.y = 4.0;
        aCode.advances = { 2.0, 2.0, 2.0 };
        aText.run.codes.push_back(aCode);
        aText.fill.visible = true;
        aText.fill.rgb = { 0.0, 0.0, 0.0 };
        aPackage.addText(aText);

        filter::ofd::PathObject aPath;
        aPath.placement.set(5.0, 5.0, 15.0, 15.0);
        aPath.fill = true;
        aPath.stroke = false;
        aPath.fillColor.visible = true;
        aPath.fillColor.rgb = { 1.0, 0.0, 0.0 };
        filter::ofd::PathCommand aMove;
        aMove.op = 'M';
        aPath.commands.push_back(aMove);
        filter::ofd::PathCommand aLine;
        aLine.op = 'L';
        aLine.points[0] = 10.0;
        aLine.points[1] = 10.0;
        aPath.commands.push_back(aLine);
        aPackage.addPath(aPath);

        filter::ofd::ImageObject aImage;
        aImage.placement.set(30.0, 30.0, 50.0, 50.0);
        aImage.placement.ctm = { 20.0, 0.0, 0.0, 20.0, 0.0, 0.0 };
        // Same bytes on both pages: the writer must reuse one resource.
        aImage.data = { 0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a, 1, 2, 3, 4 };
        aImage.extension = u"png"_ustr;
        aPackage.addImage(aImage);
        aPackage.endPage();
    }

    utl::TempFileNamed aTarget;
    aTarget.EnableKillingFile();
    OUString aError;
    CPPUNIT_ASSERT_MESSAGE(OUStringToOString(aError, RTL_TEXTENCODING_UTF8).getStr(),
                           aPackage.store(aTarget.GetURL(), aError));
    CPPUNIT_ASSERT(aError.isEmpty());
    CPPUNIT_ASSERT_EQUAL(sal_Int32(2), aPackage.getPageCount());

    std::string aContent;
    CPPUNIT_ASSERT(readAll(aTarget.GetURL(), aContent));
    // The container holds the mandatory parts of an OFD package.
    CPPUNIT_ASSERT(contains(aContent, "OFD.xml"));
    CPPUNIT_ASSERT(contains(aContent, "Doc_0/Document.xml"));
    CPPUNIT_ASSERT(contains(aContent, "Doc_0/PublicRes.xml"));
    CPPUNIT_ASSERT(contains(aContent, "Doc_0/DocumentRes.xml"));
    CPPUNIT_ASSERT(contains(aContent, "Doc_0/Pages/Page_0/Content.xml"));
    CPPUNIT_ASSERT(contains(aContent, "Doc_0/Pages/Page_1/Content.xml"));

    std::string aDocument;
    CPPUNIT_ASSERT(readEntry(aContent, "Doc_0/Document.xml", aDocument));
    // Page locations are relative to the document part.
    CPPUNIT_ASSERT(contains(aDocument, "BaseLoc=\"Pages/Page_0/Content.xml\""));
    CPPUNIT_ASSERT(contains(aDocument, "BaseLoc=\"Pages/Page_1/Content.xml\""));
    CPPUNIT_ASSERT(contains(aDocument, "<ofd:PublicRes>PublicRes.xml</ofd:PublicRes>"));
    CPPUNIT_ASSERT(contains(aDocument, "<ofd:DocumentRes>DocumentRes.xml</ofd:DocumentRes>"));

    // Every page keeps its own physical size, in millimetres.
    std::string aPage;
    CPPUNIT_ASSERT(readEntry(aContent, "Doc_0/Pages/Page_0/Content.xml", aPage));
    CPPUNIT_ASSERT(contains(aPage, "<ofd:PhysicalBox>0 0 210 297</ofd:PhysicalBox>"));
    // Text is written as a text object with per character advances and colours.
    CPPUNIT_ASSERT(contains(aPage, "<ofd:TextObject"));
    CPPUNIT_ASSERT(contains(aPage, "DeltaX=\"2 2 2\""));
    CPPUNIT_ASSERT(contains(aPage, "<ofd:FillColor ColorSpace=\"1\" Value=\"0 0 0\"/>"));
    CPPUNIT_ASSERT(contains(aPage, "<ofd:PathObject"));
    CPPUNIT_ASSERT(contains(aPage, "<ofd:ImageObject"));
    CPPUNIT_ASSERT(readEntry(aContent, "Doc_0/Pages/Page_1/Content.xml", aPage));
    CPPUNIT_ASSERT(contains(aPage, "<ofd:PhysicalBox>0 0 148 210</ofd:PhysicalBox>"));

    // Images are written once and referenced from both pages.
    std::string aResources;
    CPPUNIT_ASSERT(readEntry(aContent, "Doc_0/DocumentRes.xml", aResources));
    CPPUNIT_ASSERT(contains(aResources, "Res/image_0.png"));
    CPPUNIT_ASSERT(!contains(aResources, "Res/image_1.png"));
}

void OfdPackageTest::testFailedStoreKeepsTarget()
{
    filter::ofd::Package aPackage;
    aPackage.startPage(210.0, 297.0);
    aPackage.endPage();

    utl::TempFileNamed aTarget;
    aTarget.EnableKillingFile();
    OUString aError;
    CPPUNIT_ASSERT(aPackage.store(aTarget.GetURL(), aError));

    std::string aBefore;
    CPPUNIT_ASSERT(readAll(aTarget.GetURL(), aBefore));
    CPPUNIT_ASSERT(!aBefore.empty());

    // A failing export must not replace the existing file.
    filter::ofd::Package aSecond;
    aSecond.startPage(210.0, 297.0);
    aSecond.endPage();
    aSecond.failNextStoreForTest();
    CPPUNIT_ASSERT(!aSecond.store(aTarget.GetURL(), aError));
    CPPUNIT_ASSERT(!aError.isEmpty());

    std::string aAfter;
    CPPUNIT_ASSERT(readAll(aTarget.GetURL(), aAfter));
    CPPUNIT_ASSERT_EQUAL(aBefore, aAfter);
}

void OfdPackageTest::testNamelessFontGetsFamily()
{
    // The mapper resolves the family of every run, so this is the last resort of
    // the package writer: an unnamed or blank font name must never reach
    // PublicRes.xml, and such runs share one font entry.
    filter::ofd::Package aPackage;
    aPackage.startPage(210.0, 297.0);
    for (const OUString& rFamily : { OUString(), u"   "_ustr })
    {
        filter::ofd::TextObject aText;
        aText.placement.set(10.0, 20.0, 60.0, 26.0);
        aText.run.familyName = rFamily;
        aText.run.size = 3.5;
        filter::ofd::TextCode aCode;
        aCode.text = u"x"_ustr;
        aCode.advances = { 2.0 };
        aText.run.codes.push_back(aCode);
        aText.fill.visible = true;
        aPackage.addText(aText);
    }
    aPackage.endPage();

    utl::TempFileNamed aTarget;
    aTarget.EnableKillingFile();
    OUString aError;
    CPPUNIT_ASSERT(aPackage.store(aTarget.GetURL(), aError));

    std::string aContent;
    CPPUNIT_ASSERT(readAll(aTarget.GetURL(), aContent));
    std::string aResources;
    CPPUNIT_ASSERT(readEntry(aContent, "Doc_0/PublicRes.xml", aResources));
    const OString aFallback
        = OUStringToOString(filter::ofd::fallbackFontFamily, RTL_TEXTENCODING_UTF8);
    CPPUNIT_ASSERT(contains(aResources, std::string("FontName=\"") + aFallback.getStr() + "\""));
    CPPUNIT_ASSERT(contains(aResources, std::string("FamilyName=\"") + aFallback.getStr() + "\""));
    CPPUNIT_ASSERT(!contains(aResources, "FontName=\"\""));
    CPPUNIT_ASSERT(!contains(aResources, "FamilyName=\"\""));
    CPPUNIT_ASSERT(!contains(aResources, "FamilyName=\"   \""));
    // One entry: the blank name is the same font as the empty one.
    size_t nFonts = 0;
    for (size_t nPos = aResources.find("<ofd:Font "); nPos != std::string::npos;
         nPos = aResources.find("<ofd:Font ", nPos + 1))
        ++nFonts;
    CPPUNIT_ASSERT_EQUAL(size_t(1), nFonts);
}

CPPUNIT_TEST_SUITE_REGISTRATION(OfdPackageTest);
CPPUNIT_PLUGIN_IMPLEMENT();

/* vim:set shiftwidth=4 softtabstop=4 expandtab: */
