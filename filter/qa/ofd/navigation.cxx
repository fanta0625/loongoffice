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

#include <com/sun/star/awt/Point.hpp>
#include <com/sun/star/awt/Size.hpp>
#include <com/sun/star/beans/UnknownPropertyException.hpp>
#include <com/sun/star/beans/XPropertySet.hpp>
#include <com/sun/star/drawing/XDrawPage.hpp>
#include <com/sun/star/drawing/XDrawPages.hpp>
#include <com/sun/star/drawing/XDrawPagesSupplier.hpp>
#include <com/sun/star/drawing/XShape.hpp>
#include <com/sun/star/drawing/XShapes.hpp>
#include <com/sun/star/lang/IndexOutOfBoundsException.hpp>
#include <com/sun/star/lang/XComponent.hpp>
#include <com/sun/star/lang/XServiceInfo.hpp>
#include <com/sun/star/uno/Any.hxx>

#include <cppu/unotype.hxx>
#include <cppuhelper/implbase.hxx>

#include <rtl/ref.hxx>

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
#include <algorithm>
#include <initializer_list>
#include <map>
#include <memory>
#include <utility>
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
    void testSkippedOutlineTitleKeepsItsChildrenBelowTheVisibleAncestor();
    void testOutlineWithoutDestination();
    void testOutlineTargetOnSkippedPage();
    void testOutlineTargetOnLaterPage();
    void testRecordedPageIsThePositionInTheOutput();
    void testUriLink();
    void testInternalLink();
    void testLinkDestAfterTheUrlReplacesIt();
    void testLinkUrlAfterTheDestReplacesIt();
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
    CPPUNIT_TEST(testSkippedOutlineTitleKeepsItsChildrenBelowTheVisibleAncestor);
    CPPUNIT_TEST(testOutlineWithoutDestination);
    CPPUNIT_TEST(testOutlineTargetOnSkippedPage);
    CPPUNIT_TEST(testOutlineTargetOnLaterPage);
    CPPUNIT_TEST(testRecordedPageIsThePositionInTheOutput);
    CPPUNIT_TEST(testUriLink);
    CPPUNIT_TEST(testInternalLink);
    CPPUNIT_TEST(testLinkDestAfterTheUrlReplacesIt);
    CPPUNIT_TEST(testLinkUrlAfterTheDestReplacesIt);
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

void PdfNavigationTest::testSkippedOutlineTitleKeepsItsChildrenBelowTheVisibleAncestor()
{
    Recording aRecording;
    vcl::PDFExtOutDevData& rData = aRecording.data();
    const sal_Int32 nDest = rData.CreateDest(destRect(), 1);
    // A heading, a heading without a title inside it, and two headings below
    // that one.  A title of blanks has no OFD node, but the chapters of the blank
    // heading are still chapters of the visible one above it.
    const sal_Int32 nChapter = rData.CreateOutlineItem(-1, u"A"_ustr, nDest);
    const sal_Int32 nBlank = rData.CreateOutlineItem(nChapter, u"   "_ustr, nDest);
    const sal_Int32 nSection = rData.CreateOutlineItem(nBlank, u"B"_ustr, nDest);
    rData.CreateOutlineItem(nSection, u"C"_ustr, nDest);

    filter::ofd::Navigation aNavigation;
    filter::ofd::appendPdfExportNavigation(rData, { 0, 1 }, aNavigation, true);

    CPPUNIT_ASSERT_EQUAL(size_t(3), aNavigation.outlines.size());
    CPPUNIT_ASSERT_EQUAL(u"A"_ustr, aNavigation.outlines[0].title);
    CPPUNIT_ASSERT_EQUAL(0, aNavigation.outlines[0].depth);
    CPPUNIT_ASSERT_EQUAL(u"B"_ustr, aNavigation.outlines[1].title);
    CPPUNIT_ASSERT_EQUAL(1, aNavigation.outlines[1].depth);
    CPPUNIT_ASSERT_EQUAL(u"C"_ustr, aNavigation.outlines[2].title);
    CPPUNIT_ASSERT_EQUAL(2, aNavigation.outlines[2].depth);
    // Every visible entry keeps its destination page.
    CPPUNIT_ASSERT_EQUAL(sal_Int32(1), aNavigation.outlines[0].page);
    CPPUNIT_ASSERT_EQUAL(sal_Int32(1), aNavigation.outlines[1].page);
}

void PdfNavigationTest::testRecordedPageIsThePositionInTheOutput()
{
    // A module numbers the pages it records with the position of the page in the
    // page set of the output: a page range of the export renumbers them, so the
    // second recorded page is the second page of the package, not the renderer
    // with that index.
    Recording aRecording;
    vcl::PDFExtOutDevData& rData = aRecording.data();
    const sal_Int32 nDest = rData.CreateDest(destRect(), 1);
    rData.CreateOutlineItem(-1, u"Chapter"_ustr, nDest);
    const sal_Int32 nLink = rData.CreateLink(destRect(), u""_ustr, 1);
    rData.SetLinkURL(nLink, u"https://example.org/"_ustr);

    filter::ofd::Navigation aNavigation;
    // Recorded page 0 was written as page 1 of the package and recorded page 1 as
    // page 3, which is what a page range of the export does to the numbering.
    filter::ofd::appendPdfExportNavigation(rData, { 1, 3 }, aNavigation, true);

    CPPUNIT_ASSERT_EQUAL(size_t(1), aNavigation.outlines.size());
    CPPUNIT_ASSERT_EQUAL(sal_Int32(3), aNavigation.outlines[0].page);
    CPPUNIT_ASSERT(aNavigation.links.find(1) == aNavigation.links.end());
    const filter::ofd::LinkAnnot* pLink = findLink(aNavigation, 3, 0);
    CPPUNIT_ASSERT(pLink);
    CPPUNIT_ASSERT(pLink->kind == filter::ofd::LinkKind::Uri);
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

void PdfNavigationTest::testLinkDestAfterTheUrlReplacesIt()
{
    Recording aRecording;
    vcl::PDFExtOutDevData& rData = aRecording.data();
    const sal_Int32 nDest = rData.CreateDest(destRect(), 2);
    const sal_Int32 nLink = rData.CreateLink(destRect(), u""_ustr, 0);
    rData.SetLinkURL(nLink, u"https://example.org/"_ustr);
    rData.SetLinkDest(nLink, nDest);

    // The recording reports the target that PDF playback uses: the destination
    // was set last, and the PDF writer writes the destination of a link that has
    // one.
    const vcl::CollectedNavigation aCollected = rData.GetCollectedNavigation();
    CPPUNIT_ASSERT_EQUAL(size_t(1), aCollected.links.size());
    CPPUNIT_ASSERT_EQUAL(nDest, aCollected.links[0].destId);
    CPPUNIT_ASSERT(aCollected.links[0].url.isEmpty());

    filter::ofd::Navigation aNavigation;
    filter::ofd::appendPdfExportNavigation(rData, { 0, 1, 2 }, aNavigation, false);

    const filter::ofd::LinkAnnot* pLink = findLink(aNavigation, 0, 0);
    CPPUNIT_ASSERT(pLink);
    CPPUNIT_ASSERT(pLink->kind == filter::ofd::LinkKind::Page);
    CPPUNIT_ASSERT_EQUAL(sal_Int32(2), pLink->page);
}

void PdfNavigationTest::testLinkUrlAfterTheDestReplacesIt()
{
    Recording aRecording;
    vcl::PDFExtOutDevData& rData = aRecording.data();
    const sal_Int32 nDest = rData.CreateDest(destRect(), 2);
    const sal_Int32 nLink = rData.CreateLink(destRect(), u""_ustr, 0);
    rData.SetLinkDest(nLink, nDest);
    rData.SetLinkURL(nLink, u"https://example.org/last"_ustr);

    // The other order: the address was set last, and PDF playback writes it.
    const vcl::CollectedNavigation aCollected = rData.GetCollectedNavigation();
    CPPUNIT_ASSERT_EQUAL(size_t(1), aCollected.links.size());
    CPPUNIT_ASSERT_EQUAL(sal_Int32(-1), aCollected.links[0].destId);
    CPPUNIT_ASSERT_EQUAL(u"https://example.org/last"_ustr, aCollected.links[0].url);

    filter::ofd::Navigation aNavigation;
    filter::ofd::appendPdfExportNavigation(rData, { 0, 1, 2 }, aNavigation, false);

    const filter::ofd::LinkAnnot* pLink = findLink(aNavigation, 0, 0);
    CPPUNIT_ASSERT(pLink);
    CPPUNIT_ASSERT(pLink->kind == filter::ofd::LinkKind::Uri);
    CPPUNIT_ASSERT_EQUAL(u"https://example.org/last"_ustr, pLink->uri);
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

namespace
{
/** A shape of a mock drawing page.

    Only what the navigation collection reads: the geometry (position, size,
    rotation, shear), the hyperlink and, for a group, the children.  A property
    that is not set stays unset, which the collection treats like a default
    value. */
class MockShape final
    : public cppu::WeakImplHelper<drawing::XShape, drawing::XShapes, beans::XPropertySet>
{
public:
    MockShape(awt::Point aPosition, awt::Size aSize, OUString aShapeType)
        : maPosition(aPosition)
        , maSize(aSize)
        , maShapeType(std::move(aShapeType))
    {
    }

    void setProperty(const OUString& rName, const uno::Any& rValue) { maProperties[rName] = rValue; }

    // drawing::XShape
    awt::Point SAL_CALL getPosition() override { return maPosition; }
    void SAL_CALL setPosition(const awt::Point& rPosition) override { maPosition = rPosition; }
    awt::Size SAL_CALL getSize() override { return maSize; }
    void SAL_CALL setSize(const awt::Size& rSize) override { maSize = rSize; }
    OUString SAL_CALL getShapeType() override { return maShapeType; }

    // drawing::XShapes, which carries container::XIndexAccess
    void SAL_CALL add(const uno::Reference<drawing::XShape>& rShape) override
    {
        maChildren.push_back(rShape);
    }
    void SAL_CALL remove(const uno::Reference<drawing::XShape>& rShape) override
    {
        maChildren.erase(std::remove(maChildren.begin(), maChildren.end(), rShape),
                         maChildren.end());
    }
    sal_Int32 SAL_CALL getCount() override { return sal_Int32(maChildren.size()); }
    uno::Any SAL_CALL getByIndex(sal_Int32 nIndex) override
    {
        if (nIndex < 0 || size_t(nIndex) >= maChildren.size())
            throw lang::IndexOutOfBoundsException();
        return uno::Any(maChildren[size_t(nIndex)]);
    }

    // container::XElementAccess
    uno::Type SAL_CALL getElementType() override
    {
        return cppu::UnoType<drawing::XShape>::get();
    }
    sal_Bool SAL_CALL hasElements() override { return !maChildren.empty(); }

    // beans::XPropertySet
    uno::Reference<beans::XPropertySetInfo> SAL_CALL getPropertySetInfo() override { return {}; }
    void SAL_CALL setPropertyValue(const OUString& rName, const uno::Any& rValue) override
    {
        maProperties[rName] = rValue;
    }
    uno::Any SAL_CALL getPropertyValue(const OUString& rName) override
    {
        const auto it = maProperties.find(rName);
        if (it == maProperties.end())
            throw beans::UnknownPropertyException(rName);
        return it->second;
    }
    void SAL_CALL addPropertyChangeListener(
        const OUString&, const uno::Reference<beans::XPropertyChangeListener>&) override
    {
    }
    void SAL_CALL removePropertyChangeListener(
        const OUString&, const uno::Reference<beans::XPropertyChangeListener>&) override
    {
    }
    void SAL_CALL addVetoableChangeListener(
        const OUString&, const uno::Reference<beans::XVetoableChangeListener>&) override
    {
    }
    void SAL_CALL removeVetoableChangeListener(
        const OUString&, const uno::Reference<beans::XVetoableChangeListener>&) override
    {
    }

private:
    awt::Point maPosition;
    awt::Size maSize;
    OUString maShapeType;
    std::map<OUString, uno::Any> maProperties;
    std::vector<uno::Reference<drawing::XShape>> maChildren;
};

/** A page of a mock presentation: its name and its shapes. */
class MockPage final : public cppu::WeakImplHelper<drawing::XDrawPage, beans::XPropertySet>
{
public:
    MockPage(OUString aName, std::vector<uno::Reference<drawing::XShape>> aShapes)
        : maName(std::move(aName))
        , maShapes(std::move(aShapes))
    {
    }

    // drawing::XDrawPage, which carries drawing::XShapes and XIndexAccess
    void SAL_CALL add(const uno::Reference<drawing::XShape>& rShape) override
    {
        maShapes.push_back(rShape);
    }
    void SAL_CALL remove(const uno::Reference<drawing::XShape>& rShape) override
    {
        maShapes.erase(std::remove(maShapes.begin(), maShapes.end(), rShape), maShapes.end());
    }
    sal_Int32 SAL_CALL getCount() override { return sal_Int32(maShapes.size()); }
    uno::Any SAL_CALL getByIndex(sal_Int32 nIndex) override
    {
        if (nIndex < 0 || size_t(nIndex) >= maShapes.size())
            throw lang::IndexOutOfBoundsException();
        return uno::Any(maShapes[size_t(nIndex)]);
    }

    // container::XElementAccess
    uno::Type SAL_CALL getElementType() override
    {
        return cppu::UnoType<drawing::XShape>::get();
    }
    sal_Bool SAL_CALL hasElements() override { return !maShapes.empty(); }

    // beans::XPropertySet: a presentation exposes the name of a slide as the read
    // only LinkDisplayName of its page.
    uno::Reference<beans::XPropertySetInfo> SAL_CALL getPropertySetInfo() override { return {}; }
    void SAL_CALL setPropertyValue(const OUString&, const uno::Any&) override {}
    uno::Any SAL_CALL getPropertyValue(const OUString& rName) override
    {
        if (rName == u"LinkDisplayName"_ustr)
            return uno::Any(maName);
        throw beans::UnknownPropertyException(rName);
    }
    void SAL_CALL addPropertyChangeListener(
        const OUString&, const uno::Reference<beans::XPropertyChangeListener>&) override
    {
    }
    void SAL_CALL removePropertyChangeListener(
        const OUString&, const uno::Reference<beans::XPropertyChangeListener>&) override
    {
    }
    void SAL_CALL addVetoableChangeListener(
        const OUString&, const uno::Reference<beans::XVetoableChangeListener>&) override
    {
    }
    void SAL_CALL removeVetoableChangeListener(
        const OUString&, const uno::Reference<beans::XVetoableChangeListener>&) override
    {
    }

private:
    OUString maName;
    std::vector<uno::Reference<drawing::XShape>> maShapes;
};

/** The page list of a mock document. */
class MockPages final : public cppu::WeakImplHelper<drawing::XDrawPages>
{
public:
    explicit MockPages(std::vector<uno::Reference<drawing::XDrawPage>> aPages)
        : maPages(std::move(aPages))
    {
    }

    uno::Reference<drawing::XDrawPage> SAL_CALL insertNewByIndex(sal_Int32) override { return {}; }
    void SAL_CALL remove(const uno::Reference<drawing::XDrawPage>&) override {}
    sal_Int32 SAL_CALL getCount() override { return sal_Int32(maPages.size()); }
    uno::Any SAL_CALL getByIndex(sal_Int32 nIndex) override
    {
        if (nIndex < 0 || size_t(nIndex) >= maPages.size())
            throw lang::IndexOutOfBoundsException();
        return uno::Any(maPages[size_t(nIndex)]);
    }

    // container::XElementAccess
    uno::Type SAL_CALL getElementType() override
    {
        return cppu::UnoType<drawing::XDrawPage>::get();
    }
    sal_Bool SAL_CALL hasElements() override { return !maPages.empty(); }

private:
    std::vector<uno::Reference<drawing::XDrawPage>> maPages;
};

/** A presentation document with pages, as collectNavigation() reads it. */
class MockDocument final
    : public cppu::WeakImplHelper<lang::XComponent, lang::XServiceInfo,
                                  drawing::XDrawPagesSupplier>
{
public:
    explicit MockDocument(std::vector<uno::Reference<drawing::XDrawPage>> aPages)
        : mxPages(new MockPages(std::move(aPages)))
    {
    }

    // lang::XComponent
    void SAL_CALL dispose() override {}
    void SAL_CALL addEventListener(const uno::Reference<lang::XEventListener>&) override {}
    void SAL_CALL removeEventListener(const uno::Reference<lang::XEventListener>&) override {}

    // lang::XServiceInfo
    OUString SAL_CALL getImplementationName() override { return u"test.MockDocument"_ustr; }
    sal_Bool SAL_CALL supportsService(const OUString& rName) override
    {
        return rName == u"com.sun.star.presentation.PresentationDocument"_ustr;
    }
    uno::Sequence<OUString> SAL_CALL getSupportedServiceNames() override
    {
        return { u"com.sun.star.presentation.PresentationDocument"_ustr };
    }

    // drawing::XDrawPagesSupplier
    uno::Reference<drawing::XDrawPages> SAL_CALL getDrawPages() override { return mxPages; }

private:
    uno::Reference<drawing::XDrawPages> mxPages;
};

/** A shape of a mock page whose geometry is given in 1/100 mm. */
rtl::Reference<MockShape> mockShape(sal_Int32 nX, sal_Int32 nY, sal_Int32 nWidth, sal_Int32 nHeight,
                                    const OUString& rShapeType = u"com.sun.star.drawing.RectangleShape"_ustr)
{
    return rtl::Reference<MockShape>(new MockShape(awt::Point(nX, nY), awt::Size(nWidth, nHeight),
                                                   rShapeType));
}

/// A container of shapes, which is what the export passes as its selection.
rtl::Reference<MockShape> mockSelection(std::initializer_list<uno::Reference<drawing::XShape>> aShapes)
{
    rtl::Reference<MockShape> xSelection
        = mockShape(0, 0, 0, 0, u"com.sun.star.drawing.Shapes"_ustr);
    for (const auto& rShape : aShapes)
        xSelection->add(rShape);
    return xSelection;
}
}

/** The navigation collection of a drawing or presentation document through its
    own interfaces (collectNavigation()). */
class ShapeNavigationTest : public CppUnit::TestFixture
{
public:
    void testSelectionCollectsOnlyTheSelectedShapes();
    void testSelectionDropsLinksIntoTheDocument();
    void testRotatedShapeAreaIsItsBoundingBox();
    void testGroupLinkAndChildLinks();
    void testSameTargetKeepsTheLargerArea();
    void testAdjacentPageButtonFollowsTheExportedPages();

    CPPUNIT_TEST_SUITE(ShapeNavigationTest);
    CPPUNIT_TEST(testSelectionCollectsOnlyTheSelectedShapes);
    CPPUNIT_TEST(testSelectionDropsLinksIntoTheDocument);
    CPPUNIT_TEST(testRotatedShapeAreaIsItsBoundingBox);
    CPPUNIT_TEST(testGroupLinkAndChildLinks);
    CPPUNIT_TEST(testSameTargetKeepsTheLargerArea);
    CPPUNIT_TEST(testAdjacentPageButtonFollowsTheExportedPages);
    CPPUNIT_TEST_SUITE_END();

private:
    /// A presentation with one page per entry of rPageNames and rPageShapes.
    uno::Reference<lang::XComponent>
    document(const std::vector<OUString>& rPageNames,
             const std::vector<std::vector<uno::Reference<drawing::XShape>>>& rPageShapes)
    {
        CPPUNIT_ASSERT_EQUAL(rPageNames.size(), rPageShapes.size());
        std::vector<uno::Reference<drawing::XDrawPage>> aPages;
        for (size_t i = 0; i < rPageNames.size(); ++i)
            aPages.push_back(new MockPage(rPageNames[i], rPageShapes[i]));
        return uno::Reference<lang::XComponent>(new MockDocument(std::move(aPages)));
    }
};

void ShapeNavigationTest::testSelectionCollectsOnlyTheSelectedShapes()
{
    // Page 1 carries a link of its own, page 2 a selected shape with another
    // link and an unselected shape with a third one.
    rtl::Reference<MockShape> xFirstPageLink = mockShape(1000, 1000, 2000, 1000);
    xFirstPageLink->setProperty(u"Hyperlink"_ustr,
                                uno::Any(u"https://example.org/page1"_ustr));
    rtl::Reference<MockShape> xSelected = mockShape(3000, 3000, 2000, 1000);
    xSelected->setProperty(u"Hyperlink"_ustr, uno::Any(u"https://example.org/selected"_ustr));
    rtl::Reference<MockShape> xUnselected = mockShape(6000, 3000, 2000, 1000);
    xUnselected->setProperty(u"Hyperlink"_ustr, uno::Any(u"https://example.org/unselected"_ustr));

    const uno::Reference<lang::XComponent> xDocument
        = document({ u"Page One"_ustr, u"Page Two"_ustr },
                   { { xFirstPageLink.get() }, { xSelected.get(), xUnselected.get() } });

    // The document itself: every exported page keeps its own links and its name.
    filter::ofd::Navigation aDocumentNavigation
        = filter::ofd::collectNavigation(xDocument, uno::Any(), { 0, 1 });
    CPPUNIT_ASSERT_EQUAL(size_t(2), aDocumentNavigation.outlines.size());
    CPPUNIT_ASSERT_EQUAL(u"Page One"_ustr, aDocumentNavigation.outlines[0].title);
    CPPUNIT_ASSERT_EQUAL(u"Page Two"_ustr, aDocumentNavigation.outlines[1].title);
    CPPUNIT_ASSERT(aDocumentNavigation.links.find(0) != aDocumentNavigation.links.end());
    CPPUNIT_ASSERT(aDocumentNavigation.links.find(1) != aDocumentNavigation.links.end());

    // The selection: one page of the package with the link of the selected shape
    // alone.  The page that carries it is not part of this output, so its name
    // and the links of the other shapes of that page are not either.
    const uno::Any aSelection = uno::Any(uno::Reference<drawing::XShapes>(
        mockSelection({ xSelected.get() }).get()));
    filter::ofd::Navigation aSelectionNavigation
        = filter::ofd::collectNavigation(xDocument, aSelection, { 0 });
    CPPUNIT_ASSERT(aSelectionNavigation.outlines.empty());
    CPPUNIT_ASSERT_EQUAL(size_t(1), aSelectionNavigation.links.size());
    const filter::ofd::LinkAnnot* pLink = findLink(aSelectionNavigation, 0, 0);
    CPPUNIT_ASSERT(pLink);
    CPPUNIT_ASSERT(pLink->kind == filter::ofd::LinkKind::Uri);
    CPPUNIT_ASSERT_EQUAL(u"https://example.org/selected"_ustr, pLink->uri);
    // The area is the page area of the shape, which is the area it is drawn at.
    CPPUNIT_ASSERT_DOUBLES_EQUAL(30.0, pLink->placement.x, 0.01);
    CPPUNIT_ASSERT_DOUBLES_EQUAL(30.0, pLink->placement.y, 0.01);
    CPPUNIT_ASSERT_DOUBLES_EQUAL(20.0, pLink->placement.width, 0.01);
    CPPUNIT_ASSERT_DOUBLES_EQUAL(10.0, pLink->placement.height, 0.01);
}

void ShapeNavigationTest::testSelectionDropsLinksIntoTheDocument()
{
    // A link of a selected shape that names a page of the document: the package
    // of a selection has no page of the document, so the link keeps no target.
    rtl::Reference<MockShape> xSelected = mockShape(1000, 1000, 2000, 1000);
    xSelected->setProperty(u"Hyperlink"_ustr, uno::Any(u"#Page Two"_ustr));
    const uno::Reference<lang::XComponent> xDocument
        = document({ u"Page One"_ustr, u"Page Two"_ustr }, { {}, { xSelected.get() } });

    const uno::Any aSelection = uno::Any(uno::Reference<drawing::XShapes>(
        mockSelection({ xSelected.get() }).get()));
    filter::ofd::Navigation aNavigation
        = filter::ofd::collectNavigation(xDocument, aSelection, { 0 });

    CPPUNIT_ASSERT(aNavigation.outlines.empty());
    CPPUNIT_ASSERT(aNavigation.links.empty());
}

void ShapeNavigationTest::testRotatedShapeAreaIsItsBoundingBox()
{
    // A 30 x 10 mm shape at (10, 20) mm, rotated by 15 degrees about its centre:
    // a reader makes the axis aligned bounding box clickable.
    rtl::Reference<MockShape> xRotated = mockShape(1000, 2000, 3000, 1000);
    xRotated->setProperty(u"Hyperlink"_ustr, uno::Any(u"https://example.org/rotated"_ustr));
    xRotated->setProperty(u"RotateAngle"_ustr, uno::Any(sal_Int32(1500)));
    const uno::Reference<lang::XComponent> xDocument
        = document({ u"Page One"_ustr }, { { xRotated.get() } });

    filter::ofd::Navigation aNavigation
        = filter::ofd::collectNavigation(xDocument, uno::Any(), { 0 });

    const filter::ofd::LinkAnnot* pLink = findLink(aNavigation, 0, 0);
    CPPUNIT_ASSERT(pLink);
    // 15 * cos(15) + 5 * sin(15) and 15 * sin(15) + 5 * cos(15).
    const double nHalfWidth = 15.0 * 0.9659258262890683 + 5.0 * 0.25881904510252074;
    const double nHalfHeight = 15.0 * 0.25881904510252074 + 5.0 * 0.9659258262890683;
    CPPUNIT_ASSERT_DOUBLES_EQUAL(25.0 - nHalfWidth, pLink->placement.x, 0.001);
    CPPUNIT_ASSERT_DOUBLES_EQUAL(25.0 - nHalfHeight, pLink->placement.y, 0.001);
    CPPUNIT_ASSERT_DOUBLES_EQUAL(2.0 * nHalfWidth, pLink->placement.width, 0.001);
    CPPUNIT_ASSERT_DOUBLES_EQUAL(2.0 * nHalfHeight, pLink->placement.height, 0.001);
}

void ShapeNavigationTest::testGroupLinkAndChildLinks()
{
    // A group with a hyperlink of its own makes its whole area clickable, and its
    // children can carry their own links.
    rtl::Reference<MockShape> xFirstChild = mockShape(3000, 3000, 2000, 1000);
    xFirstChild->setProperty(u"Hyperlink"_ustr, uno::Any(u"https://example.org/child"_ustr));
    rtl::Reference<MockShape> xSecondChild = mockShape(6000, 4000, 2000, 1000);
    rtl::Reference<MockShape> xGroup = mockShape(2000, 2000, 10000, 5000,
                                                 u"com.sun.star.drawing.GroupShape"_ustr);
    xGroup->setProperty(u"Hyperlink"_ustr, uno::Any(u"https://example.org/group"_ustr));
    xGroup->add(xFirstChild.get());
    xGroup->add(xSecondChild.get());
    const uno::Reference<lang::XComponent> xDocument
        = document({ u"Page One"_ustr }, { { xGroup.get() } });

    filter::ofd::Navigation aNavigation
        = filter::ofd::collectNavigation(xDocument, uno::Any(), { 0 });

    const filter::ofd::LinkAnnot* pGroupLink = findLink(aNavigation, 0, 0);
    CPPUNIT_ASSERT(pGroupLink);
    CPPUNIT_ASSERT_EQUAL(u"https://example.org/group"_ustr, pGroupLink->uri);
    CPPUNIT_ASSERT_DOUBLES_EQUAL(20.0, pGroupLink->placement.x, 0.01);
    CPPUNIT_ASSERT_DOUBLES_EQUAL(20.0, pGroupLink->placement.y, 0.01);
    CPPUNIT_ASSERT_DOUBLES_EQUAL(100.0, pGroupLink->placement.width, 0.01);
    CPPUNIT_ASSERT_DOUBLES_EQUAL(50.0, pGroupLink->placement.height, 0.01);

    const filter::ofd::LinkAnnot* pChildLink = findLink(aNavigation, 0, 1);
    CPPUNIT_ASSERT(pChildLink);
    CPPUNIT_ASSERT_EQUAL(u"https://example.org/child"_ustr, pChildLink->uri);
    CPPUNIT_ASSERT_DOUBLES_EQUAL(30.0, pChildLink->placement.x, 0.01);
    CPPUNIT_ASSERT_DOUBLES_EQUAL(30.0, pChildLink->placement.y, 0.01);
    // The child without a hyperlink adds nothing.
    CPPUNIT_ASSERT_EQUAL(size_t(2), aNavigation.links.at(0).size());
}

void ShapeNavigationTest::testSameTargetKeepsTheLargerArea()
{
    Recording aRecording;
    VirtualDevice& rDevice = aRecording.device();
    vcl::PDFExtOutDevData& rData = aRecording.data();
    rDevice.SetMapMode(MapMode(MapUnit::Map100thMM));
    // A text link of 100 x 30 mm at (20, 40) mm.
    const sal_Int32 nLink
        = rData.CreateLink(tools::Rectangle(Point(2000, 4000), Size(10000, 3000)), u""_ustr, 0);
    rData.SetLinkURL(nLink, u"https://example.org/nested"_ustr);

    // A shape link with the same target inside that area, collected first.  Both
    // areas name the same part of the page, so one annotation is written, and it
    // is the larger one: writing the smaller one would make the part of the text
    // link around the shape unclickable.
    filter::ofd::Navigation aNavigation;
    filter::ofd::LinkAnnot aShapeLink;
    aShapeLink.placement.set(20.0, 40.0, 30.0, 45.0);
    aShapeLink.kind = filter::ofd::LinkKind::Uri;
    aShapeLink.uri = u"https://example.org/nested"_ustr;
    aNavigation.links[0].push_back(aShapeLink);

    filter::ofd::appendPdfExportNavigation(rData, { 0 }, aNavigation, false);

    CPPUNIT_ASSERT_EQUAL(size_t(1), aNavigation.links.at(0).size());
    const filter::ofd::LinkAnnot& rLink = aNavigation.links.at(0)[0];
    CPPUNIT_ASSERT_DOUBLES_EQUAL(20.0, rLink.placement.x, 0.01);
    CPPUNIT_ASSERT_DOUBLES_EQUAL(40.0, rLink.placement.y, 0.01);
    CPPUNIT_ASSERT_DOUBLES_EQUAL(100.0, rLink.placement.width, 0.01);
    CPPUNIT_ASSERT_DOUBLES_EQUAL(30.0, rLink.placement.height, 0.01);
}

void ShapeNavigationTest::testAdjacentPageButtonFollowsTheExportedPages()
{
    Recording aRecording;
    vcl::PDFExtOutDevData& rData = aRecording.data();
    const tools::Rectangle aButtonRect(Point(1000, 1000), Size(3000, 2000));
    // "next page" on output page 1: the recording numbers the pages of the
    // output, so the destination is output page 2.
    const sal_Int32 nNextPage = rData.CreateDest(aButtonRect, 1);
    const sal_Int32 nFirstButton = rData.CreateLink(aButtonRect, u"next"_ustr, 0);
    rData.SetLinkDest(nFirstButton, nNextPage);
    // "next page" on the last output page: sd clamps the destination to the last
    // page of the document, which the export skipped because it is hidden.
    const sal_Int32 nClampedPage = rData.CreateDest(aButtonRect, 2);
    const sal_Int32 nLastButton = rData.CreateLink(aButtonRect, u"next"_ustr, 1);
    rData.SetLinkDest(nLastButton, nClampedPage);

    filter::ofd::Navigation aNavigation;
    // The export wrote the document pages 0 and 2 (page 1 is hidden) as the
    // output pages 0 and 1.
    filter::ofd::appendPdfExportNavigation(rData, { 0, 2 }, aNavigation, false);

    // The button of the first page jumps over the hidden page to the next page of
    // the package.
    const filter::ofd::LinkAnnot* pLink = findLink(aNavigation, 0, 0);
    CPPUNIT_ASSERT(pLink);
    CPPUNIT_ASSERT(pLink->kind == filter::ofd::LinkKind::Page);
    CPPUNIT_ASSERT_EQUAL(sal_Int32(2), pLink->page);
    // The last page has no next page in the package, so the clamped destination
    // keeps no target and the link is dropped.
    CPPUNIT_ASSERT(aNavigation.links.find(2) == aNavigation.links.end());
}

CPPUNIT_TEST_SUITE_REGISTRATION(ShapeNavigationTest);

/* vim:set shiftwidth=4 softtabstop=4 expandtab: */
