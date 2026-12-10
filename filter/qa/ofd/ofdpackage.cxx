/* -*- Mode: C++; tab-width: 4; indent-tabs-mode: nil; c-basic-offset: 4 -*- */
/*
 * This file is part of the LibreOffice project.
 *
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 */

#include <filter/ofd/OfdPackage.hxx>

#include "zipreader.hxx"

#include <osl/file.hxx>
#include <tools/stream.hxx>
#include <unotools/tempfile.hxx>

#include <cppunit/TestAssert.h>
#include <cppunit/extensions/HelperMacros.h>
#include <cppunit/plugin/TestPlugIn.h>
#include <cppunit/TestFixture.h>

#include <cstring>
#include <string>
#include <vector>

using namespace css;

namespace
{
bool contains(const std::string& rContent, std::string_view rNeedle)
{
    return rContent.find(rNeedle) != std::string::npos;
}

/// Adds one page with a single text object, so that the page content of two
/// packages can differ in a controlled way.
void addTextPage(filter::ofd::Package& rPackage, const OUString& rText)
{
    rPackage.startPage(210.0, 297.0);
    filter::ofd::TextObject aText;
    aText.placement.set(10.0, 20.0, 60.0, 26.0);
    aText.run.familyName = u"Liberation Serif"_ustr;
    aText.run.size = 3.5;
    filter::ofd::TextCode aCode;
    aCode.text = rText;
    aCode.x = 0.5;
    aCode.y = 4.0;
    aCode.advances.assign(size_t(rText.getLength()), 2.0);
    aText.run.codes.push_back(aCode);
    aText.fill.visible = true;
    rPackage.addText(aText);
    rPackage.endPage();
}

/// Writes the package and returns the OFD.xml part of the container.
std::string storeAndReadOfdXml(filter::ofd::Package& rPackage)
{
    utl::TempFileNamed aTarget;
    aTarget.EnableKillingFile();
    OUString aError;
    CPPUNIT_ASSERT_MESSAGE(OUStringToOString(aError, RTL_TEXTENCODING_UTF8).getStr(),
                           rPackage.store(aTarget.GetURL(), aError));
    std::string aZip;
    CPPUNIT_ASSERT(ofdtest::readAll(aTarget.GetURL(), aZip));
    std::string aXml;
    CPPUNIT_ASSERT(ofdtest::readEntry(aZip, "OFD.xml", aXml));
    return aXml;
}
}

class OfdPackageTest : public CppUnit::TestFixture
{
public:

    void testPageGeometryAndResources();
    void testFailedStoreKeepsTarget();
    void testNamelessFontGetsFamily();
    void testDocInfoMetadata();
    void testDocInfoOmitsEmptyFields();
    void testDocIdStaysForIdenticalContent();
    void testDocIdChangesWithContent();

    CPPUNIT_TEST_SUITE(OfdPackageTest);
    CPPUNIT_TEST(testPageGeometryAndResources);
    CPPUNIT_TEST(testFailedStoreKeepsTarget);
    CPPUNIT_TEST(testNamelessFontGetsFamily);
    CPPUNIT_TEST(testDocInfoMetadata);
    CPPUNIT_TEST(testDocInfoOmitsEmptyFields);
    CPPUNIT_TEST(testDocIdStaysForIdenticalContent);
    CPPUNIT_TEST(testDocIdChangesWithContent);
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
    CPPUNIT_ASSERT(ofdtest::readAll(aTarget.GetURL(), aContent));
    // The container holds the mandatory parts of an OFD package.
    CPPUNIT_ASSERT(contains(aContent, "OFD.xml"));
    CPPUNIT_ASSERT(contains(aContent, "Doc_0/Document.xml"));
    CPPUNIT_ASSERT(contains(aContent, "Doc_0/PublicRes.xml"));
    CPPUNIT_ASSERT(contains(aContent, "Doc_0/DocumentRes.xml"));
    CPPUNIT_ASSERT(contains(aContent, "Doc_0/Pages/Page_0/Content.xml"));
    CPPUNIT_ASSERT(contains(aContent, "Doc_0/Pages/Page_1/Content.xml"));

    std::string aDocument;
    CPPUNIT_ASSERT(ofdtest::readEntry(aContent, "Doc_0/Document.xml", aDocument));
    // Page locations are relative to the document part.
    CPPUNIT_ASSERT(contains(aDocument, "BaseLoc=\"Pages/Page_0/Content.xml\""));
    CPPUNIT_ASSERT(contains(aDocument, "BaseLoc=\"Pages/Page_1/Content.xml\""));
    CPPUNIT_ASSERT(contains(aDocument, "<ofd:PublicRes>PublicRes.xml</ofd:PublicRes>"));
    CPPUNIT_ASSERT(contains(aDocument, "<ofd:DocumentRes>DocumentRes.xml</ofd:DocumentRes>"));

    // Every page keeps its own physical size, in millimetres.
    std::string aPage;
    CPPUNIT_ASSERT(ofdtest::readEntry(aContent, "Doc_0/Pages/Page_0/Content.xml", aPage));
    CPPUNIT_ASSERT(contains(aPage, "<ofd:PhysicalBox>0 0 210 297</ofd:PhysicalBox>"));
    // Text is written as a text object with per character advances and colours.
    CPPUNIT_ASSERT(contains(aPage, "<ofd:TextObject"));
    CPPUNIT_ASSERT(contains(aPage, "DeltaX=\"2 2 2\""));
    CPPUNIT_ASSERT(contains(aPage, "<ofd:FillColor ColorSpace=\"1\" Value=\"0 0 0\"/>"));
    CPPUNIT_ASSERT(contains(aPage, "<ofd:PathObject"));
    CPPUNIT_ASSERT(contains(aPage, "<ofd:ImageObject"));
    CPPUNIT_ASSERT(ofdtest::readEntry(aContent, "Doc_0/Pages/Page_1/Content.xml", aPage));
    CPPUNIT_ASSERT(contains(aPage, "<ofd:PhysicalBox>0 0 148 210</ofd:PhysicalBox>"));

    // Images are written once and referenced from both pages.
    std::string aResources;
    CPPUNIT_ASSERT(ofdtest::readEntry(aContent, "Doc_0/DocumentRes.xml", aResources));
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
    CPPUNIT_ASSERT(ofdtest::readAll(aTarget.GetURL(), aBefore));
    CPPUNIT_ASSERT(!aBefore.empty());

    // A failing export must not replace the existing file.
    filter::ofd::Package aSecond;
    aSecond.startPage(210.0, 297.0);
    aSecond.endPage();
    aSecond.failNextStoreForTest();
    CPPUNIT_ASSERT(!aSecond.store(aTarget.GetURL(), aError));
    CPPUNIT_ASSERT(!aError.isEmpty());

    std::string aAfter;
    CPPUNIT_ASSERT(ofdtest::readAll(aTarget.GetURL(), aAfter));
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
    CPPUNIT_ASSERT(ofdtest::readAll(aTarget.GetURL(), aContent));
    std::string aResources;
    CPPUNIT_ASSERT(ofdtest::readEntry(aContent, "Doc_0/PublicRes.xml", aResources));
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

void OfdPackageTest::testDocInfoMetadata()
{
    // Title, author, subject and keywords reach the DocInfo of OFD.xml; the
    // creator stays the product name and an XML hostile title is escaped.
    filter::ofd::Package aPackage;
    aPackage.setTitle(u"OFD \u5143\u6570\u636e & \u6807\u8bc6"_ustr);
    aPackage.setAuthor(u"\u5f20\u4e09 <qa@example.org>"_ustr);
    aPackage.setSubject(u"\u5143\u6570\u636e\u6d4b\u8bd5"_ustr);
    aPackage.setKeywords(u"ofd, metadata"_ustr);
    addTextPage(aPackage, u"OFD"_ustr);

    const std::string aXml = storeAndReadOfdXml(aPackage);
    CPPUNIT_ASSERT_EQUAL(std::string("OFD \u5143\u6570\u636e &amp; \u6807\u8bc6"),
                         ofdtest::elementText(aXml, "Title"));
    CPPUNIT_ASSERT_EQUAL(std::string("\u5f20\u4e09 &lt;qa@example.org&gt;"),
                         ofdtest::elementText(aXml, "Author"));
    CPPUNIT_ASSERT_EQUAL(std::string("\u5143\u6570\u636e\u6d4b\u8bd5"),
                         ofdtest::elementText(aXml, "Subject"));
    CPPUNIT_ASSERT_EQUAL(std::string("ofd, metadata"), ofdtest::elementText(aXml, "Keywords"));
    // The creator is the product, not the author of the document.
    CPPUNIT_ASSERT_EQUAL(std::string("LoongOffice"), ofdtest::elementText(aXml, "Creator"));
    CPPUNIT_ASSERT_EQUAL(std::string("26.2"), ofdtest::elementText(aXml, "CreatorVersion"));

    // The document carries a real identity: 32 hexadecimal digits, not zero.
    const std::string aDocId = ofdtest::elementText(aXml, "DocID");
    CPPUNIT_ASSERT_MESSAGE(aDocId, ofdtest::isDocId(aDocId));
}

void OfdPackageTest::testDocInfoOmitsEmptyFields()
{
    // A document without metadata writes no empty DocInfo elements: an empty
    // element would make readers show an empty title instead of none.
    filter::ofd::Package aPackage;
    aPackage.setTitle(u"   "_ustr);
    aPackage.setCreator(u""_ustr);
    addTextPage(aPackage, u"OFD"_ustr);

    const std::string aXml = storeAndReadOfdXml(aPackage);
    CPPUNIT_ASSERT(!contains(aXml, "<ofd:Title>"));
    CPPUNIT_ASSERT(!contains(aXml, "<ofd:Author>"));
    CPPUNIT_ASSERT(!contains(aXml, "<ofd:Subject>"));
    CPPUNIT_ASSERT(!contains(aXml, "<ofd:Keywords>"));
    // An empty creator falls back to the product name.
    CPPUNIT_ASSERT_EQUAL(std::string("LoongOffice"), ofdtest::elementText(aXml, "Creator"));
    CPPUNIT_ASSERT(ofdtest::isDocId(ofdtest::elementText(aXml, "DocID")));
}

void OfdPackageTest::testDocIdStaysForIdenticalContent()
{
    // The DocID is derived from the content, so two exports of the same
    // document carry the same identifier: a re-export stays comparable.
    auto build = [](filter::ofd::Package& rPackage) {
        rPackage.setTitle(u"OFD"_ustr);
        rPackage.setAuthor(u"QA"_ustr);
        addTextPage(rPackage, u"identical"_ustr);
    };

    filter::ofd::Package aFirst;
    build(aFirst);
    filter::ofd::Package aSecond;
    build(aSecond);
    const std::string aFirstXml = storeAndReadOfdXml(aFirst);
    const std::string aSecondXml = storeAndReadOfdXml(aSecond);
    const std::string aDocId = ofdtest::elementText(aFirstXml, "DocID");
    CPPUNIT_ASSERT(ofdtest::isDocId(aDocId));
    CPPUNIT_ASSERT_EQUAL(aDocId, ofdtest::elementText(aSecondXml, "DocID"));

    // Storing the same package twice keeps the identifier as well.
    const std::string aAgainXml = storeAndReadOfdXml(aFirst);
    CPPUNIT_ASSERT_EQUAL(aDocId, ofdtest::elementText(aAgainXml, "DocID"));
}

void OfdPackageTest::testDocIdChangesWithContent()
{
    // A changed document must not keep the identifier of the previous version.
    auto docIdOf = [](const OUString& rTitle, const OUString& rText) {
        filter::ofd::Package aPackage;
        aPackage.setTitle(rTitle);
        addTextPage(aPackage, rText);
        const std::string aDocId = ofdtest::elementText(storeAndReadOfdXml(aPackage), "DocID");
        CPPUNIT_ASSERT(ofdtest::isDocId(aDocId));
        return aDocId;
    };

    const std::string aOriginal = docIdOf(u"OFD"_ustr, u"content"_ustr);
    // Only the metadata changes.
    CPPUNIT_ASSERT(aOriginal != docIdOf(u"OFD 2"_ustr, u"content"_ustr));
    // Only the page content changes.
    CPPUNIT_ASSERT(aOriginal != docIdOf(u"OFD"_ustr, u"changed"_ustr));
}

CPPUNIT_TEST_SUITE_REGISTRATION(OfdPackageTest);
CPPUNIT_PLUGIN_IMPLEMENT();

/* vim:set shiftwidth=4 softtabstop=4 expandtab: */
