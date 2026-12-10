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

/// Stores the package and returns the whole ZIP container.
std::string storeAndReadZip(filter::ofd::Package& rPackage)
{
    utl::TempFileNamed aTarget;
    aTarget.EnableKillingFile();
    OUString aError;
    CPPUNIT_ASSERT_MESSAGE(OUStringToOString(aError, RTL_TEXTENCODING_UTF8).getStr(),
                           rPackage.store(aTarget.GetURL(), aError));
    std::string aZip;
    CPPUNIT_ASSERT(ofdtest::readAll(aTarget.GetURL(), aZip));
    return aZip;
}

/// Identifier of the nPage-th <ofd:Page> element of the document part.
std::string pageIdOf(const std::string& rDocument, size_t nPage)
{
    const std::string aOpen = "<ofd:Page ID=\"";
    size_t nPos = 0;
    for (size_t i = 0; i <= nPage; ++i)
    {
        nPos = rDocument.find(aOpen, nPos);
        CPPUNIT_ASSERT(nPos != std::string::npos);
        nPos += aOpen.size();
    }
    return rDocument.substr(nPos, rDocument.find('"', nPos) - nPos);
}

/// Number of occurrences of a needle in a text.
int countOf(const std::string& rContent, std::string_view rNeedle)
{
    int nCount = 0;
    for (size_t nPos = rContent.find(rNeedle); nPos != std::string::npos;
         nPos = rContent.find(rNeedle, nPos + rNeedle.size()))
        ++nCount;
    return nCount;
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
    void testOutlineStructure();
    void testOutlineWithoutDestination();
    void testNavigationPartsAreOptional();
    void testLinkAnnotations();

    CPPUNIT_TEST_SUITE(OfdPackageTest);
    CPPUNIT_TEST(testPageGeometryAndResources);
    CPPUNIT_TEST(testFailedStoreKeepsTarget);
    CPPUNIT_TEST(testNamelessFontGetsFamily);
    CPPUNIT_TEST(testDocInfoMetadata);
    CPPUNIT_TEST(testDocInfoOmitsEmptyFields);
    CPPUNIT_TEST(testDocIdStaysForIdenticalContent);
    CPPUNIT_TEST(testDocIdChangesWithContent);
    CPPUNIT_TEST(testOutlineStructure);
    CPPUNIT_TEST(testOutlineWithoutDestination);
    CPPUNIT_TEST(testNavigationPartsAreOptional);
    CPPUNIT_TEST(testLinkAnnotations);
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

void OfdPackageTest::testOutlineStructure()
{
    // The outline is a pre-order tree that the standard nests directly inside a
    // node; every entry jumps to the page it belongs to and carries an escaped
    // title.  A depth that skips a level is clamped, a blank title is dropped.
    filter::ofd::Package aPackage;
    for (int nPage = 0; nPage < 3; ++nPage)
    {
        aPackage.startPage(210.0, 297.0);
        aPackage.endPage();
    }
    std::vector<filter::ofd::OutlineEntry> aEntries{
        { u"Chapter \"One\" & <more>"_ustr, 0, 0 },
        { u"Section 1.1"_ustr, 1, 1 },
        { u"Section 1.2"_ustr, 1, -1 },
        { u"   "_ustr, 1, 2 },
        { u"Chapter Two"_ustr, 0, 2 },
        // A depth that skips a level is written as one level deeper than the
        // previous entry, so the tree stays well formed.
        { u"Deep"_ustr, 5, 0 },
        { u"No Page"_ustr, -3, 99 },
    };
    aPackage.setOutlines(aEntries);
    CPPUNIT_ASSERT_EQUAL(size_t(6), aPackage.getOutlineCount());

    const std::string aZip = storeAndReadZip(aPackage);
    std::string aDocument;
    CPPUNIT_ASSERT(ofdtest::readEntry(aZip, "Doc_0/Document.xml", aDocument));
    const std::string aFirst = pageIdOf(aDocument, 0);
    const std::string aSecond = pageIdOf(aDocument, 1);
    const std::string aThird = pageIdOf(aDocument, 2);

    auto action = [](const std::string& rPageId) {
        return "<ofd:Actions><ofd:Action Event=\"CLICK\"><ofd:Goto><ofd:Dest PageID=\""
               + rPageId + "\"/></ofd:Goto></ofd:Action></ofd:Actions>";
    };
    const std::string aExpected
        = "<ofd:Outlines>"
          "<ofd:OutlineElem Title=\"Chapter &quot;One&quot; &amp; &lt;more&gt;\">"
          + action(aFirst)
          + "<ofd:OutlineElem Title=\"Section 1.1\">" + action(aSecond) + "</ofd:OutlineElem>"
          // An entry without a destination carries no action at all.
          "<ofd:OutlineElem Title=\"Section 1.2\"></ofd:OutlineElem>"
          "</ofd:OutlineElem>"
          "<ofd:OutlineElem Title=\"Chapter Two\">"
          + action(aThird)
          + "<ofd:OutlineElem Title=\"Deep\">" + action(aFirst) + "</ofd:OutlineElem>"
          "</ofd:OutlineElem>"
          // page 99 does not exist, so the entry keeps its title only.
          "<ofd:OutlineElem Title=\"No Page\"></ofd:OutlineElem>"
          "</ofd:Outlines>";
    CPPUNIT_ASSERT_MESSAGE(aDocument, contains(aDocument, aExpected));
    // One block only: the pages carry no annotations and the container holds no
    // annotation parts.
    CPPUNIT_ASSERT_EQUAL(1, countOf(aDocument, "<ofd:Outlines>"));
    CPPUNIT_ASSERT(!contains(aDocument, "<ofd:Annotations>"));
    CPPUNIT_ASSERT(!contains(aZip, "Annotations/"));
    // The outline is part of the content the DocID is derived from.
    filter::ofd::Package aPlain;
    for (int nPage = 0; nPage < 3; ++nPage)
    {
        aPlain.startPage(210.0, 297.0);
        aPlain.endPage();
    }
    const std::string aPlainId = ofdtest::elementText(storeAndReadOfdXml(aPlain), "DocID");
    CPPUNIT_ASSERT(ofdtest::isDocId(aPlainId));
    CPPUNIT_ASSERT(aPlainId != ofdtest::elementText(storeAndReadOfdXml(aPackage), "DocID"));
}

void OfdPackageTest::testOutlineWithoutDestination()
{
    // A single entry that names no page is still a valid outline node; a
    // package with only titles has no annotation parts.
    filter::ofd::Package aPackage;
    aPackage.setOutlines({ { u"Only a title"_ustr, 0, -1 } });
    addTextPage(aPackage, u"OFD"_ustr);

    const std::string aZip = storeAndReadZip(aPackage);
    std::string aDocument;
    CPPUNIT_ASSERT(ofdtest::readEntry(aZip, "Doc_0/Document.xml", aDocument));
    CPPUNIT_ASSERT(contains(aDocument,
                            "<ofd:Outlines><ofd:OutlineElem Title=\"Only a title\"></ofd:OutlineElem>"
                            "</ofd:Outlines>"));
    CPPUNIT_ASSERT(!contains(aDocument, "<ofd:Actions>"));

    // An outline that is cleared again writes nothing.
    filter::ofd::Package aSecond;
    aSecond.setOutlines({ { u"Gone"_ustr, 0, -1 } });
    aSecond.setOutlines({});
    addTextPage(aSecond, u"OFD"_ustr);
    std::string aSecondDocument;
    CPPUNIT_ASSERT(ofdtest::readEntry(storeAndReadZip(aSecond), "Doc_0/Document.xml", aSecondDocument));
    CPPUNIT_ASSERT(!contains(aSecondDocument, "<ofd:Outlines>"));
}

void OfdPackageTest::testNavigationPartsAreOptional()
{
    // Without outline or links the package is the one the earlier export wrote:
    // no Outlines element, no Annotations element and no annotation part.  This
    // is what keeps every existing export byte for byte unchanged.
    filter::ofd::Package aPackage;
    addTextPage(aPackage, u"no navigation"_ustr);

    const std::string aZip = storeAndReadZip(aPackage);
    std::string aDocument;
    CPPUNIT_ASSERT(ofdtest::readEntry(aZip, "Doc_0/Document.xml", aDocument));
    CPPUNIT_ASSERT(!contains(aDocument, "Outline"));
    CPPUNIT_ASSERT(!contains(aDocument, "Annot"));
    CPPUNIT_ASSERT(contains(aDocument, "</ofd:Pages></ofd:Document>"));
    CPPUNIT_ASSERT(!contains(aZip, "Annotations"));
    CPPUNIT_ASSERT(!contains(aZip, "PageAnnot"));
    // Links of pages that were never added are not written either.
    filter::ofd::LinkAnnot aLink;
    aLink.placement.set(10.0, 10.0, 20.0, 20.0);
    aLink.uri = u"https://example.org"_ustr;
    filter::ofd::Package aSecond;
    aSecond.addLink(3, aLink);
    addTextPage(aSecond, u"no page 3 to link"_ustr);
    std::string aSecondDocument;
    CPPUNIT_ASSERT(
        ofdtest::readEntry(storeAndReadZip(aSecond), "Doc_0/Document.xml", aSecondDocument));
    CPPUNIT_ASSERT(!contains(aSecondDocument, "<ofd:Annotations>"));
}

void OfdPackageTest::testLinkAnnotations()
{
    // Link areas become OFD annotations of type Link: Document.xml points at an
    // annotation index, the index names the file of every page with a link, and
    // that file carries the area and the action.
    filter::ofd::Package aPackage;
    for (int nPage = 0; nPage < 2; ++nPage)
    {
        aPackage.startPage(210.0, 297.0);
        aPackage.endPage();
    }

    filter::ofd::LinkAnnot aUriLink;
    aUriLink.placement.set(10.0, 20.0, 40.0, 25.5);
    aUriLink.kind = filter::ofd::LinkKind::Uri;
    aUriLink.uri = u"https://example.org/?a=1&b=\"2\""_ustr;
    aPackage.addLink(0, aUriLink);

    filter::ofd::LinkAnnot aPageLink;
    aPageLink.placement.set(50.0, 60.0, 80.0, 70.0);
    aPageLink.kind = filter::ofd::LinkKind::Page;
    aPageLink.page = 1;
    aPackage.addLink(0, aPageLink);

    // An area without an extent and a link without a target are not written.
    filter::ofd::LinkAnnot aEmptyArea;
    aEmptyArea.placement.set(5.0, 5.0, 5.0, 9.0);
    aEmptyArea.uri = u"https://example.org/dropped"_ustr;
    aPackage.addLink(0, aEmptyArea);
    filter::ofd::LinkAnnot aEmptyUri;
    aEmptyUri.placement.set(5.0, 5.0, 10.0, 10.0);
    aEmptyUri.uri = u"   "_ustr;
    aPackage.addLink(0, aEmptyUri);
    // A page target that is not part of the package is dropped on writing.
    filter::ofd::LinkAnnot aUnknownPage;
    aUnknownPage.placement.set(5.0, 5.0, 10.0, 10.0);
    aUnknownPage.kind = filter::ofd::LinkKind::Page;
    aUnknownPage.page = 7;
    aPackage.addLink(0, aUnknownPage);

    const std::string aZip = storeAndReadZip(aPackage);
    std::string aDocument;
    CPPUNIT_ASSERT(ofdtest::readEntry(aZip, "Doc_0/Document.xml", aDocument));
    const std::string aFirst = pageIdOf(aDocument, 0);
    const std::string aSecond = pageIdOf(aDocument, 1);
    CPPUNIT_ASSERT(contains(aDocument, "<ofd:Annotations>Annotations/Annotations.xml"
                                        "</ofd:Annotations></ofd:Document>"));

    std::string aIndex;
    CPPUNIT_ASSERT(ofdtest::readEntry(aZip, "Doc_0/Annotations/Annotations.xml", aIndex));
    CPPUNIT_ASSERT_MESSAGE(aIndex, contains(aIndex, "<ofd:Page PageID=\"" + aFirst
                                                       + "\"><ofd:FileLoc>Page_0.xml"
                                                         "</ofd:FileLoc></ofd:Page>"));
    // Only page 0 carries links.
    CPPUNIT_ASSERT_EQUAL(1, countOf(aIndex, "<ofd:Page "));

    std::string aPage;
    CPPUNIT_ASSERT(ofdtest::readEntry(aZip, "Doc_0/Annotations/Page_0.xml", aPage));
    CPPUNIT_ASSERT_MESSAGE(aPage, contains(aPage, "Type=\"Link\" Visible=\"true\""));
    CPPUNIT_ASSERT(contains(aPage, "<ofd:Appearance Boundary=\"10 20 30 5.5\"/>"));
    CPPUNIT_ASSERT(contains(aPage, "<ofd:Appearance Boundary=\"50 60 30 10\"/>"));
    CPPUNIT_ASSERT(contains(aPage, "<ofd:URI URI=\"https://example.org/?a=1&amp;b=&quot;2&quot;\"/>"));
    CPPUNIT_ASSERT(contains(aPage, "<ofd:Goto><ofd:Dest PageID=\"" + aSecond
                                       + "\"/></ofd:Goto>"));
    CPPUNIT_ASSERT(!contains(aPage, "dropped"));
    // Two annotations, ids allocated from the unit id space of the package.
    CPPUNIT_ASSERT_EQUAL(2, countOf(aPage, "<ofd:Annot "));

    // MaxUnitID covers the annotation ids, as the standard requires.
    const std::string aMaxUnitId = ofdtest::elementText(aDocument, "MaxUnitID");
    CPPUNIT_ASSERT(!aMaxUnitId.empty());
    const long nMaxUnitId = std::strtol(aMaxUnitId.c_str(), nullptr, 10);
    CPPUNIT_ASSERT(nMaxUnitId > 0);
    for (size_t nPos = aPage.find("<ofd:Annot ID=\""); nPos != std::string::npos;
         nPos = aPage.find("<ofd:Annot ID=\"", nPos + 1))
    {
        const size_t nId = nPos + std::strlen("<ofd:Annot ID=\"");
        const std::string aId = aPage.substr(nId, aPage.find('"', nId) - nId);
        CPPUNIT_ASSERT(std::strtol(aId.c_str(), nullptr, 10) <= nMaxUnitId);
    }
}

CPPUNIT_TEST_SUITE_REGISTRATION(OfdPackageTest);
CPPUNIT_PLUGIN_IMPLEMENT();
/* vim:set shiftwidth=4 softtabstop=4 expandtab: */
