/* -*- Mode: C++; tab-width: 4; indent-tabs-mode: nil; c-basic-offset: 4 -*- */
/*
 * This file is part of the LibreOffice project.
 *
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 */

#include <sal/config.h>

#include "ofdnavigation.hxx"

#include <filter/ofd/OfdPackage.hxx>

#include <tools/fract.hxx>
#include <tools/gen.hxx>
#include <tools/mapunit.hxx>
#include <vcl/mapmod.hxx>
#include <vcl/outdev.hxx>
#include <vcl/pdf/PDFNote.hxx>
#include <vcl/pdfextoutdevdata.hxx>
#include <vcl/vclptr.hxx>
#include <vcl/virdev.hxx>

#include <test/bootstrapfixture.hxx>

#include <cppunit/extensions/HelperMacros.h>

#include <cmath>
#include <memory>
#include <vector>

using namespace css;

namespace
{
/// Page geometry of the tests: A4, and a page origin that is not (0,0) so that
/// a conversion that ignores the origin or the Y direction shows up.
constexpr double constPageWidthMM = 210.0;
constexpr double constPageHeightMM = 297.0;

/// A recording device with a vcl::PDFExtOutDevData, like the OFD export uses.
class Recording
{
public:
    Recording()
        : mxDevice(VclPtr<VirtualDevice>::Create(DeviceFormat::WITHOUT_ALPHA))
    {
        mxDevice->SetReferenceDevice(VirtualDevice::RefDevMode::PDF1);
        mxDevice->SetMapMode(MapMode(MapUnit::Map100thMM));
        mxDevice->EnableOutput(false);
        mpData = std::make_unique<vcl::PDFExtOutDevData>(*mxDevice);
        mxDevice->SetExtOutDevData(mpData.get());
    }

    ~Recording() { mxDevice->SetExtOutDevData(nullptr); }

    VirtualDevice& device() { return *mxDevice; }
    vcl::PDFExtOutDevData& data() { return *mpData; }

private:
    VclPtr<VirtualDevice> mxDevice;
    // The device must outlive the data it carries.
    std::unique_ptr<vcl::PDFExtOutDevData> mpData;
};

/// Map mode Writer records with while it lays a page out: twips, moved to the
/// top left corner of the page.
MapMode twipMapMode(const Point& rPageOrigin)
{
    MapMode aMapMode(MapUnit::MapTwip);
    aMapMode.SetOrigin(Point(-rPageOrigin.X(), -rPageOrigin.Y()));
    return aMapMode;
}

const filter::ofd::LinkAnnot* findLink(const filter::ofd::Navigation& rNavigation,
                                      sal_Int32 nPage, size_t nIndex)
{
    const auto it = rNavigation.links.find(nPage);
    if (it == rNavigation.links.end() || nIndex >= it->second.size())
        return nullptr;
    return &it->second[nIndex];
}
}

/** The navigation data of a Writer style recording becomes the outline and the
    link annotations of the package. */
class PdfNavigationTest : public test::BootstrapFixture
{
public:
    void testOutlineBecomesATree();
    void testOutlineSkipsEmptyTitles();
    void testOutlineWithoutDestination();
    void testOutlineTargetOnSkippedPage();
    void testOutlineTargetOnLaterPage();
    void testUriLink();
    void testInternalLink();
    void testLinkWithoutTargetIsDropped();
    void testZeroAreaLinkIsDropped();
    void testDuplicateLinksAreKeptOnce();
    void testShapeLinkWinsOverRecordedLink();
    void testRecordedIdsSurviveForeignActions();
    void testPendingBookmarkUrlCompletesTheLink();
    void testUnresolvedBookmarkKeepsNoTarget();
    void testOutlineIsOptional();

    CPPUNIT_TEST_SUITE(PdfNavigationTest);
    CPPUNIT_TEST(testOutlineBecomesATree);
    CPPUNIT_TEST(testOutlineSkipsEmptyTitles);
    CPPUNIT_TEST(testOutlineWithoutDestination);
    CPPUNIT_TEST(testOutlineTargetOnSkippedPage);
    CPPUNIT_TEST(testOutlineTargetOnLaterPage);
    CPPUNIT_TEST(testUriLink);
    CPPUNIT_TEST(testInternalLink);
    CPPUNIT_TEST(testLinkWithoutTargetIsDropped);
    CPPUNIT_TEST(testZeroAreaLinkIsDropped);
    CPPUNIT_TEST(testDuplicateLinksAreKeptOnce);
    CPPUNIT_TEST(testShapeLinkWinsOverRecordedLink);
    CPPUNIT_TEST(testRecordedIdsSurviveForeignActions);
    CPPUNIT_TEST(testPendingBookmarkUrlCompletesTheLink);
    CPPUNIT_TEST(testUnresolvedBookmarkKeepsNoTarget);
    CPPUNIT_TEST(testOutlineIsOptional);
    CPPUNIT_TEST_SUITE_END();
};

namespace
{
/// Geometry of a destination recorded for a heading on a page.
tools::Rectangle destRect()
{
    return tools::Rectangle(Point(567, 1134), Size(5670, 284));
}
}

void PdfNavigationTest::testOutlineBecomesATree()
{
    Recording aRecording;
    vcl::PDFExtOutDevData& rData = aRecording.data();
    const sal_Int32 nDestOne = rData.CreateDest(destRect(), 0);
    const sal_Int32 nChapter
        = rData.CreateOutlineItem(-1, u"Chapter One"_ustr, nDestOne);
    const sal_Int32 nDestTwo = rData.CreateDest(destRect(), 0);
    const sal_Int32 nSection
        = rData.CreateOutlineItem(nChapter, u"Section 1.1"_ustr, nDestTwo);
    const sal_Int32 nDestThree = rData.CreateDest(destRect(), 0);
    rData.CreateOutlineItem(nSection, u"Subsection 1.1.1"_ustr, nDestThree);
    const sal_Int32 nDestFour = rData.CreateDest(destRect(), 2);
    rData.CreateOutlineItem(-1, u"Chapter Two"_ustr, nDestFour);

    filter::ofd::Navigation aNavigation;
    const std::vector<sal_Int32> aRendererPages{ 0, 1, 2 };
    filter::ofd::appendPdfExportNavigation(rData, aRendererPages, aNavigation, true);

    CPPUNIT_ASSERT_EQUAL(size_t(4), aNavigation.outlines.size());
    CPPUNIT_ASSERT_EQUAL(u"Chapter One"_ustr, aNavigation.outlines[0].title);
    CPPUNIT_ASSERT_EQUAL(0, aNavigation.outlines[0].depth);
    CPPUNIT_ASSERT_EQUAL(sal_Int32(0), aNavigation.outlines[0].page);
    CPPUNIT_ASSERT_EQUAL(u"Section 1.1"_ustr, aNavigation.outlines[1].title);
    CPPUNIT_ASSERT_EQUAL(1, aNavigation.outlines[1].depth);
    CPPUNIT_ASSERT_EQUAL(u"Subsection 1.1.1"_ustr, aNavigation.outlines[2].title);
    CPPUNIT_ASSERT_EQUAL(2, aNavigation.outlines[2].depth);
    CPPUNIT_ASSERT_EQUAL(u"Chapter Two"_ustr, aNavigation.outlines[3].title);
    CPPUNIT_ASSERT_EQUAL(0, aNavigation.outlines[3].depth);
    CPPUNIT_ASSERT_EQUAL(sal_Int32(2), aNavigation.outlines[3].page);
}

void PdfNavigationTest::testOutlineSkipsEmptyTitles()
{
    Recording aRecording;
    vcl::PDFExtOutDevData& rData = aRecording.data();
    const sal_Int32 nDest = rData.CreateDest(destRect(), 0);
    rData.CreateOutlineItem(-1, u"   "_ustr, nDest);
    rData.CreateOutlineItem(-1, u"Chapter"_ustr, nDest);

    filter::ofd::Navigation aNavigation;
    filter::ofd::appendPdfExportNavigation(rData, { 0 }, aNavigation, true);

    // An OFD outline node requires a title, and a title of blanks is none.
    CPPUNIT_ASSERT_EQUAL(size_t(1), aNavigation.outlines.size());
    CPPUNIT_ASSERT_EQUAL(u"Chapter"_ustr, aNavigation.outlines[0].title);
}

void PdfNavigationTest::testOutlineWithoutDestination()
{
    Recording aRecording;
    aRecording.data().CreateOutlineItem(-1, u"Chapter"_ustr, -1);

    filter::ofd::Navigation aNavigation;
    filter::ofd::appendPdfExportNavigation(aRecording.data(), { 0 }, aNavigation, true);

    CPPUNIT_ASSERT_EQUAL(size_t(1), aNavigation.outlines.size());
    // No destination: the entry is written, but without an action.
    CPPUNIT_ASSERT_EQUAL(sal_Int32(-1), aNavigation.outlines[0].page);
}

void PdfNavigationTest::testOutlineTargetOnSkippedPage()
{
    Recording aRecording;
    vcl::PDFExtOutDevData& rData = aRecording.data();
    const sal_Int32 nDest = rData.CreateDest(destRect(), 1);
    rData.CreateOutlineItem(-1, u"Chapter"_ustr, nDest);

    filter::ofd::Navigation aNavigation;
    // The second renderer is a hidden slide the export skipped.
    filter::ofd::appendPdfExportNavigation(rData, { 0, -1 }, aNavigation, true);

    CPPUNIT_ASSERT_EQUAL(size_t(1), aNavigation.outlines.size());
    CPPUNIT_ASSERT_EQUAL(sal_Int32(-1), aNavigation.outlines[0].page);
}

void PdfNavigationTest::testOutlineTargetOnLaterPage()
{
    Recording aRecording;
    vcl::PDFExtOutDevData& rData = aRecording.data();
    // The three renderers of the document, of which the first was skipped.
    const sal_Int32 nDest = rData.CreateDest(destRect(), 2);
    rData.CreateOutlineItem(-1, u"Chapter"_ustr, nDest);

    filter::ofd::Navigation aNavigation;
    filter::ofd::appendPdfExportNavigation(rData, { -1, 0, 1 }, aNavigation, true);

    CPPUNIT_ASSERT_EQUAL(size_t(1), aNavigation.outlines.size());
    CPPUNIT_ASSERT_EQUAL(sal_Int32(1), aNavigation.outlines[0].page);
}

void PdfNavigationTest::testUriLink()
{
    Recording aRecording;
    VirtualDevice& rDevice = aRecording.device();
    vcl::PDFExtOutDevData& rData = aRecording.data();
    // Writer records a link while the map mode is twips and its origin is the
    // top left corner of the page, so the recorded point is a page coordinate.
    rDevice.SetMapMode(twipMapMode(Point(1000, 2000)));
    const sal_Int32 nLink
        = rData.CreateLink(tools::Rectangle(Point(5670, 5670), Size(2835, 284)), u""_ustr, 0);
    rData.SetLinkURL(nLink, u"https://example.org/ofd?a=1&b=2"_ustr);

    filter::ofd::Navigation aNavigation;
    filter::ofd::appendPdfExportNavigation(rData, { 0 }, aNavigation, false);

    const filter::ofd::LinkAnnot* pLink = findLink(aNavigation, 0, 0);
    CPPUNIT_ASSERT(pLink);
    CPPUNIT_ASSERT(pLink->kind == filter::ofd::LinkKind::Uri);
    CPPUNIT_ASSERT_EQUAL(u"https://example.org/ofd?a=1&b=2"_ustr, pLink->uri);
    // The map mode origin is part of the conversion: 5670 twips minus the page
    // origin are 4670 twips, 82.36 mm, and 3670 twips, 64.73 mm.  The rect keeps
    // its Y direction, so the area is page relative like an OFD boundary.
    CPPUNIT_ASSERT_DOUBLES_EQUAL(82.36, pLink->placement.x, 0.02);
    CPPUNIT_ASSERT_DOUBLES_EQUAL(64.73, pLink->placement.y, 0.02);
    CPPUNIT_ASSERT_DOUBLES_EQUAL(50.01, pLink->placement.width, 0.02);
    CPPUNIT_ASSERT_DOUBLES_EQUAL(5.01, pLink->placement.height, 0.02);
}

void PdfNavigationTest::testInternalLink()
{
    Recording aRecording;
    vcl::PDFExtOutDevData& rData = aRecording.data();
    const sal_Int32 nDest = rData.CreateDest(destRect(), 2);
    const sal_Int32 nLink = rData.CreateLink(destRect(), u""_ustr, 0);
    rData.SetLinkDest(nLink, nDest);

    filter::ofd::Navigation aNavigation;
    filter::ofd::appendPdfExportNavigation(rData, { 0, 1, 2 }, aNavigation, false);

    const filter::ofd::LinkAnnot* pLink = findLink(aNavigation, 0, 0);
    CPPUNIT_ASSERT(pLink);
    CPPUNIT_ASSERT(pLink->kind == filter::ofd::LinkKind::Page);
    CPPUNIT_ASSERT_EQUAL(sal_Int32(2), pLink->page);
}

void PdfNavigationTest::testLinkWithoutTargetIsDropped()
{
    Recording aRecording;
    // A link whose target was never set: the EditEngine recorded a link of a
    // URL field that nobody resolved, and an OFD link needs an action.
    aRecording.data().CreateLink(destRect(), u""_ustr, 0);

    filter::ofd::Navigation aNavigation;
    filter::ofd::appendPdfExportNavigation(aRecording.data(), { 0 }, aNavigation, false);

    CPPUNIT_ASSERT(aNavigation.links.empty());
}

void PdfNavigationTest::testZeroAreaLinkIsDropped()
{
    Recording aRecording;
    vcl::PDFExtOutDevData& rData = aRecording.data();
    const sal_Int32 nLink
        = rData.CreateLink(tools::Rectangle(Point(1000, 1000), Size(0, 300)), u""_ustr, 0);
    rData.SetLinkURL(nLink, u"https://example.org/"_ustr);

    filter::ofd::Navigation aNavigation;
    filter::ofd::appendPdfExportNavigation(rData, { 0 }, aNavigation, false);

    CPPUNIT_ASSERT(aNavigation.links.empty());
}

void PdfNavigationTest::testDuplicateLinksAreKeptOnce()
{
    Recording aRecording;
    vcl::PDFExtOutDevData& rData = aRecording.data();
    // The helper runs on the first and on the last page and may record the same
    // area twice; a package must carry it once.
    for (int nRun = 0; nRun < 2; ++nRun)
    {
        const sal_Int32 nLink = rData.CreateLink(destRect(), u""_ustr, 0);
        rData.SetLinkURL(nLink, u"https://example.org/"_ustr);
    }
    const sal_Int32 nOther = rData.CreateLink(destRect(), u""_ustr, 0);
    rData.SetLinkURL(nOther, u"https://example.org/second"_ustr);

    filter::ofd::Navigation aNavigation;
    filter::ofd::appendPdfExportNavigation(rData, { 0 }, aNavigation, false);

    const auto it = aNavigation.links.find(0);
    CPPUNIT_ASSERT(it != aNavigation.links.end());
    // The duplicate is dropped, the second address on the same area is not.
    CPPUNIT_ASSERT_EQUAL(size_t(2), it->second.size());
    CPPUNIT_ASSERT_EQUAL(u"https://example.org/"_ustr, it->second[0].uri);
    CPPUNIT_ASSERT_EQUAL(u"https://example.org/second"_ustr, it->second[1].uri);
}

void PdfNavigationTest::testShapeLinkWinsOverRecordedLink()
{
    Recording aRecording;
    vcl::PDFExtOutDevData& rData = aRecording.data();
    // The click interaction of a presentation shape: its rectangle in 1/100 mm.
    VirtualDevice& rDevice = aRecording.device();
    rDevice.SetMapMode(MapMode(MapUnit::Map100thMM));
    const sal_Int32 nLink
        = rData.CreateLink(tools::Rectangle(Point(2000, 4000), Size(10000, 3000)), u""_ustr, 0);
    rData.SetLinkURL(nLink, u"https://example.org/ofd"_ustr);

    filter::ofd::Navigation aNavigation;
    // The hyperlink of the same shape, which the document itself provides.
    filter::ofd::LinkAnnot aShapeLink;
    aShapeLink.placement.set(20.0, 40.0, 120.0, 70.0);
    aShapeLink.kind = filter::ofd::LinkKind::Uri;
    aShapeLink.uri = u"https://example.org/ofd"_ustr;
    aNavigation.links[0].push_back(aShapeLink);

    filter::ofd::appendPdfExportNavigation(rData, { 0 }, aNavigation, false);

    CPPUNIT_ASSERT_EQUAL(size_t(1), aNavigation.links.at(0).size());
    CPPUNIT_ASSERT_DOUBLES_EQUAL(20.0, aNavigation.links.at(0)[0].placement.x, 0.01);
}

void PdfNavigationTest::testRecordedIdsSurviveForeignActions()
{
    Recording aRecording;
    vcl::PDFExtOutDevData& rData = aRecording.data();
    // Notes, screen annotations, form controls and destinations share the id
    // sequence with the links, so a link that follows them keeps its target.
    rData.CreateNote(destRect(), vcl::pdf::PDFNote(), tools::Rectangle(), 0);
    rData.CreateNamedDest(u"target"_ustr, destRect(), 1);
    rData.RegisterDest();
    const sal_Int32 nDest = rData.CreateDest(destRect(), 1);
    const sal_Int32 nLink = rData.CreateLink(destRect(), u""_ustr, 0);
    rData.SetLinkDest(nLink, nDest);
    const sal_Int32 nUriLink = rData.CreateLink(destRect(), u""_ustr, 0);
    rData.SetLinkURL(nUriLink, u"https://example.org/"_ustr);

    filter::ofd::Navigation aNavigation;
    filter::ofd::appendPdfExportNavigation(rData, { 0, 1 }, aNavigation, false);

    const auto it = aNavigation.links.find(0);
    CPPUNIT_ASSERT(it != aNavigation.links.end());
    CPPUNIT_ASSERT_EQUAL(size_t(2), it->second.size());
    CPPUNIT_ASSERT(it->second[0].kind == filter::ofd::LinkKind::Page);
    CPPUNIT_ASSERT_EQUAL(sal_Int32(1), it->second[0].page);
    CPPUNIT_ASSERT_EQUAL(u"https://example.org/"_ustr, it->second[1].uri);
}

void PdfNavigationTest::testPendingBookmarkUrlCompletesTheLink()
{
    Recording aRecording;
    vcl::PDFExtOutDevData& rData = aRecording.data();
    // What the drawinglayer records for a URL field of an EditEngine text: the
    // link, plus the URL in the pending bookmark list.
    const sal_Int32 nLink = rData.CreateLink(destRect(), u""_ustr, 0);
    vcl::PDFExtOutDevBookmarkEntry aBookmark;
    aBookmark.nLinkId = nLink;
    aBookmark.aBookmark = "https://example.org/text";
    rData.GetBookmarks().push_back(aBookmark);

    filter::ofd::Navigation aNavigation;
    filter::ofd::appendPdfExportNavigation(rData, { 0 }, aNavigation, false);

    const filter::ofd::LinkAnnot* pLink = findLink(aNavigation, 0, 0);
    CPPUNIT_ASSERT(pLink);
    CPPUNIT_ASSERT(pLink->kind == filter::ofd::LinkKind::Uri);
    CPPUNIT_ASSERT_EQUAL(u"https://example.org/text"_ustr, pLink->uri);
}

void PdfNavigationTest::testUnresolvedBookmarkKeepsNoTarget()
{
    Recording aRecording;
    vcl::PDFExtOutDevData& rData = aRecording.data();
    // A link to a bookmark of the document that no module resolved: the name of
    // a bookmark is not a page of the package, so nothing is written for it.
    const sal_Int32 nLink = rData.CreateLink(destRect(), u""_ustr, 0);
    vcl::PDFExtOutDevBookmarkEntry aBookmark;
    aBookmark.nLinkId = nLink;
    aBookmark.aBookmark = "#Chapter_1";
    rData.GetBookmarks().push_back(aBookmark);

    filter::ofd::Navigation aNavigation;
    filter::ofd::appendPdfExportNavigation(rData, { 0 }, aNavigation, false);

    CPPUNIT_ASSERT(aNavigation.links.empty());
}

void PdfNavigationTest::testOutlineIsOptional()
{
    Recording aRecording;
    vcl::PDFExtOutDevData& rData = aRecording.data();
    const sal_Int32 nDest = rData.CreateDest(destRect(), 0);
    rData.CreateOutlineItem(-1, u"Sheet1"_ustr, nDest);
    const sal_Int32 nLink = rData.CreateLink(destRect(), u""_ustr, 0);
    rData.SetLinkURL(nLink, u"https://example.org/"_ustr);

    filter::ofd::Navigation aNavigation;
    // A sheet list is not an outline of a document, so the caller can ask for
    // the link areas alone.
    filter::ofd::appendPdfExportNavigation(rData, { 0 }, aNavigation, false);

    CPPUNIT_ASSERT(aNavigation.outlines.empty());
    CPPUNIT_ASSERT_EQUAL(size_t(1), aNavigation.links.at(0).size());
}

CPPUNIT_TEST_SUITE_REGISTRATION(PdfNavigationTest);

/* vim:set shiftwidth=4 softtabstop=4 expandtab: */
