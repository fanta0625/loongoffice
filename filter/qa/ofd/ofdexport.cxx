/* -*- Mode: C++; tab-width: 4; indent-tabs-mode: nil; c-basic-offset: 4 -*- */
/*
 * This file is part of the LibreOffice project.
 *
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 */

#include <sal/config.h>

#include "ofdexport.hxx"

#include "zipreader.hxx"

#include <com/sun/star/awt/Size.hpp>
#include <com/sun/star/awt/XDevice.hpp>
#include <com/sun/star/awt/XGraphics.hpp>
#include <com/sun/star/beans/NamedValue.hpp>
#include <com/sun/star/beans/PropertyValue.hpp>
#include <com/sun/star/beans/XPropertyContainer.hpp>
#include <com/sun/star/document/XDocumentProperties.hpp>
#include <com/sun/star/document/XDocumentPropertiesSupplier.hpp>
#include <com/sun/star/document/XFilter.hpp>
#include <com/sun/star/embed/XStorage.hpp>
#include <com/sun/star/lang/Locale.hpp>
#include <com/sun/star/util/DateTime.hpp>
#include <com/sun/star/io/IOException.hpp>
#include <com/sun/star/io/XOutputStream.hpp>
#include <com/sun/star/lang/XComponent.hpp>
#include <com/sun/star/lang/XServiceInfo.hpp>
#include <com/sun/star/frame/XController.hpp>
#include <com/sun/star/sheet/XSelectedSheetsSupplier.hpp>
#include <com/sun/star/task/XStatusIndicator.hpp>
#include <com/sun/star/util/Color.hpp>
#include <com/sun/star/view/XRenderable.hpp>

#include <comphelper/propertyvalue.hxx>
#include <comphelper/scopeguard.hxx>
#include <comphelper/sequence.hxx>
#include <cppuhelper/implbase.hxx>
#include <osl/file.hxx>
#include <osl/process.h>
#include <rtl/ref.hxx>
#include <rtl/string.hxx>
#include <tools/gen.hxx>
#include <tools/stream.hxx>
#include <toolkit/helper/vclunohelper.hxx>
#include <unotools/tempfile.hxx>
#include <vcl/outdev.hxx>
#include <vcl/pdfextoutdevdata.hxx>

#include <test/bootstrapfixture.hxx>

#include <cppunit/extensions/HelperMacros.h>
#include <cppunit/plugin/TestPlugIn.h>

#include <algorithm>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

using namespace css;

namespace
{
/// Content of a file, or an empty vector when it does not exist.
std::string readFileBytes(const OUString& rURL)
{
    SvFileStream aStream(rURL, StreamMode::READ);
    if (!aStream.IsOpen())
        return {};
    std::string aContent;
    aContent.resize(aStream.remainingSize());
    if (!aContent.empty())
        aStream.ReadBytes(aContent.data(), aContent.size());
    return aContent;
}

/** ID of the page of a package whose content is rBaseLoc.

    Document.xml writes every page as <ofd:Page ID="..." BaseLoc="Pages/Page_N/
    Content.xml"/>, so the ID of a page is the last one before its BaseLoc. */
std::string pageIdOf(const std::string& rDocumentXml, std::string_view rBaseLoc)
{
    const std::string aAttribute = "BaseLoc=\"" + std::string(rBaseLoc) + "\"";
    const size_t nBaseLoc = rDocumentXml.find(aAttribute);
    if (nBaseLoc == std::string::npos)
        return {};
    const size_t nId = rDocumentXml.rfind("ID=\"", nBaseLoc);
    if (nId == std::string::npos)
        return {};
    const size_t nValue = nId + 4;
    const size_t nEnd = rDocumentXml.find('"', nValue);
    if (nEnd == std::string::npos)
        return {};
    return rDocumentXml.substr(nValue, nEnd - nValue);
}

/// Test stream that mimics the temporary medium SfxObjectShell::ExportTo uses.
class MemoryStream final : public cppu::WeakImplHelper<io::XOutputStream>
{
public:
    std::vector<sal_Int8> maContent;

    void SAL_CALL writeBytes(const uno::Sequence<sal_Int8>& rData) override
    {
        maContent.insert(maContent.end(), rData.begin(), rData.end());
    }
    void SAL_CALL flush() override {}
    void SAL_CALL closeOutput() override {}
};

/** Stream of the caller that accepts the data and fails afterwards, in
    flush().  The package therefore already reached the stream when the export
    reports the failure, which is what the caller has to cope with. */
class FailingFlushStream final : public cppu::WeakImplHelper<io::XOutputStream>
{
public:
    std::vector<sal_Int8> maContent;

    void SAL_CALL writeBytes(const uno::Sequence<sal_Int8>& rData) override
    {
        maContent.insert(maContent.end(), rData.begin(), rData.end());
    }
    void SAL_CALL flush() override
    {
        throw io::IOException(u"flush of the output stream failed"_ustr, nullptr);
    }
    void SAL_CALL closeOutput() override {}
};

/// Stream of the caller that already rejects the data.
class FailingWriteStream final : public cppu::WeakImplHelper<io::XOutputStream>
{
public:
    void SAL_CALL writeBytes(const uno::Sequence<sal_Int8>&) override
    {
        throw io::IOException(u"write to the output stream failed"_ustr, nullptr);
    }
    void SAL_CALL flush() override {}
    void SAL_CALL closeOutput() override {}
};

/// Status indicator that can react on the progress callbacks of the filter.
class MockStatusIndicator final : public cppu::WeakImplHelper<task::XStatusIndicator>
{
public:
    std::function<void()> maOnEnd;
    sal_Int32 mnStarted = 0;
    sal_Int32 mnLastValue = 0;
    bool mbEnded = false;

    void SAL_CALL start(const OUString&, sal_Int32) override { ++mnStarted; }
    void SAL_CALL end() override
    {
        mbEnded = true;
        if (maOnEnd)
            maOnEnd();
    }
    void SAL_CALL setText(const OUString&) override {}
    void SAL_CALL setValue(sal_Int32 nValue) override { mnLastValue = nValue; }
    void SAL_CALL reset() override {}
};

/// Attributes of XDocumentProperties the OFD export does not read.
#define MOCK_UNUSED_PROPERTY(TYPE, NAME)                                                    \
    TYPE SAL_CALL get##NAME() override { return TYPE(); }                                   \
    void SAL_CALL set##NAME(const TYPE&) override {}

/** Document properties as the export reads them: Title, Author, Subject and
    Keywords are stored, every other attribute and operation of the interface is
    not supported. */
class MockDocumentProperties final
    : public cppu::WeakImplHelper<document::XDocumentProperties>
{
public:
    OUString maTitle;
    OUString maAuthor;
    OUString maSubject;
    uno::Sequence<OUString> maKeywords;

    OUString SAL_CALL getTitle() override { return maTitle; }
    void SAL_CALL setTitle(const OUString& rTitle) override { maTitle = rTitle; }
    OUString SAL_CALL getAuthor() override { return maAuthor; }
    void SAL_CALL setAuthor(const OUString& rAuthor) override { maAuthor = rAuthor; }
    OUString SAL_CALL getSubject() override { return maSubject; }
    void SAL_CALL setSubject(const OUString& rSubject) override { maSubject = rSubject; }
    uno::Sequence<OUString> SAL_CALL getKeywords() override { return maKeywords; }
    void SAL_CALL setKeywords(const uno::Sequence<OUString>& rKeywords) override
    {
        maKeywords = rKeywords;
    }

    MOCK_UNUSED_PROPERTY(OUString, Generator)
    MOCK_UNUSED_PROPERTY(util::DateTime, CreationDate)
    MOCK_UNUSED_PROPERTY(OUString, Description)
    MOCK_UNUSED_PROPERTY(lang::Locale, Language)
    MOCK_UNUSED_PROPERTY(OUString, ModifiedBy)
    MOCK_UNUSED_PROPERTY(util::DateTime, ModificationDate)
    MOCK_UNUSED_PROPERTY(OUString, PrintedBy)
    MOCK_UNUSED_PROPERTY(util::DateTime, PrintDate)
    MOCK_UNUSED_PROPERTY(OUString, TemplateName)
    MOCK_UNUSED_PROPERTY(OUString, TemplateURL)
    MOCK_UNUSED_PROPERTY(util::DateTime, TemplateDate)
    MOCK_UNUSED_PROPERTY(OUString, AutoloadURL)
    MOCK_UNUSED_PROPERTY(OUString, DefaultTarget)
    MOCK_UNUSED_PROPERTY(uno::Sequence<beans::NamedValue>, DocumentStatistics)
    // These three setters raise IllegalArgumentException, so they take their
    // value by value.
    sal_Int32 SAL_CALL getAutoloadSecs() override { return 0; }
    void SAL_CALL setAutoloadSecs(sal_Int32) override {}
    sal_Int16 SAL_CALL getEditingCycles() override { return 0; }
    void SAL_CALL setEditingCycles(sal_Int16) override {}
    sal_Int32 SAL_CALL getEditingDuration() override { return 0; }
    void SAL_CALL setEditingDuration(sal_Int32) override {}

    void SAL_CALL resetUserData(const OUString&) override {}
    uno::Reference<beans::XPropertyContainer> SAL_CALL getUserDefinedProperties() override
    {
        return {};
    }
    void SAL_CALL loadFromStorage(const uno::Reference<embed::XStorage>&,
                                  const uno::Sequence<beans::PropertyValue>&) override
    {
    }
    void SAL_CALL loadFromMedium(const OUString&,
                                 const uno::Sequence<beans::PropertyValue>&) override
    {
    }
    void SAL_CALL storeToStorage(const uno::Reference<embed::XStorage>&,
                                 const uno::Sequence<beans::PropertyValue>&) override
    {
    }
    void SAL_CALL storeToMedium(const OUString&,
                                const uno::Sequence<beans::PropertyValue>&) override
    {
    }
};

#undef MOCK_UNUSED_PROPERTY

/** A document that renders a fixed number of pages into the render device and
    can fail or cancel on a given page. */
class MockRenderable final
    : public cppu::WeakImplHelper<view::XRenderable, lang::XComponent, lang::XServiceInfo,
                                  document::XDocumentPropertiesSupplier>
{
public:
    MockRenderable(sal_Int32 nPages, sal_Int32 nFailPage, sal_Int32 nCancelPage)
        : mnPages(nPages)
        , mnFailPage(nFailPage)
        , mnCancelPage(nCancelPage)
    {
    }

    std::function<void()> maOnRender;
    sal_Int32 mnRenderCalls = 0;
    /// Pages the document declares as excluded (a hidden slide), 0 based.
    std::vector<sal_Int32> maExcludedPages;
    /// Pages that draw nothing at all (an empty page), 0 based.
    std::vector<sal_Int32> maEmptyPages;
    /// Renderer indices that were rendered, in the order of the calls.
    std::vector<sal_Int32> maRenderedPages;
    /// Value of the ExportHiddenSlides option of the last render call.
    bool mbExportHiddenSlides = false;
    /// Selection the pagination was requested with, last call.
    uno::Any maSelection;
    /// Document properties of this document; empty when it has none.
    uno::Reference<document::XDocumentProperties> mxProperties;
    /// Paper size of every page (1/100 mm); when empty every page is A4 portrait.
    std::vector<awt::Size> maPageSizes;
    /// Value of the PerPageSize option of the last pagination request.
    bool mbPerPageSize = false;
    /// Value of the IsSkipEmptyPages option of the last pagination request.
    bool mbSkipEmptyPages = true;
    /// IsFirstPage/IsLastPage of every getRenderer and render call, in order.
    std::vector<std::pair<bool, bool>> maPageBoundary;
    /// IsFirstPage/IsLastPage of every render call, in order: the flags the
    /// module sees when it draws the page (checked by the acceptance run through
    /// the LO_OFD_DEBUG log as well).
    std::vector<std::pair<bool, bool>> maRenderBoundary;
    /// Render options of the last pagination request, by name.
    std::vector<beans::PropertyValue> maRenderOptions;
    /// Services the document reports; a presentation has presenter notes pages.
    std::vector<OUString> maServices;
    /// Renderer count of the notes pages, -1 for as many as the slides.
    sal_Int32 mnNotesPages = -1;
    /// Paper size of the notes pages (1/100 mm), empty for 215.9 x 279.4 mm.
    std::vector<awt::Size> maNotesPageSizes;
    /// ExportNotesPages value of the last pagination request.
    bool mbExportNotesPages = false;
    /// Whether a rendered page was a notes page, in the order of the renders.
    std::vector<bool> maRenderedNotes;
    /// Whether the renderer records navigation data the way a text document does.
    bool mbRecordNavigation = false;
    /// Page numbers the renderer recorded navigation for, in the order of the renders.
    std::vector<sal_Int32> maRecordedNavigationPages;

    /// Whether an option of the pagination request was set, and its value.
    template <typename T> bool optionOf(std::u16string_view rName, T& rValue) const
    {
        for (const auto& rOption : maRenderOptions)
        {
            if (rOption.Name == rName)
                return bool(rOption.Value >>= rValue);
        }
        return false;
    }

    bool hasOption(std::u16string_view rName) const
    {
        for (const auto& rOption : maRenderOptions)
            if (rOption.Name == rName)
                return true;
        return false;
    }

    awt::Size pageSizeOf(sal_Int32 nIndex) const
    {
        if (size_t(nIndex) < maPageSizes.size())
            return maPageSizes[nIndex];
        return awt::Size(21000, 29700);
    }

    sal_Int32 notesPageCount() const { return mnNotesPages < 0 ? mnPages : mnNotesPages; }

    awt::Size notesPageSizeOf(sal_Int32 nIndex) const
    {
        if (size_t(nIndex) < maNotesPageSizes.size())
            return maNotesPageSizes[nIndex];
        return awt::Size(21590, 27940);
    }

    /// ExportNotesPages of a render call (sd draws the page kind it is asked for).
    static bool notesPassOf(const uno::Sequence<beans::PropertyValue>& rOptions)
    {
        bool bNotes = false;
        for (const auto& rOption : rOptions)
            if (rOption.Name == "ExportNotesPages")
                rOption.Value >>= bNotes;
        return bNotes;
    }

    OUString SAL_CALL getImplementationName() override { return u"test.MockRenderable"_ustr; }

    sal_Bool SAL_CALL supportsService(const OUString& rName) override
    {
        return std::find(maServices.begin(), maServices.end(), rName) != maServices.end();
    }

    uno::Sequence<OUString> SAL_CALL getSupportedServiceNames() override
    {
        return comphelper::containerToSequence(maServices);
    }

    static std::pair<bool, bool> pageBoundaryOf(const uno::Sequence<beans::PropertyValue>& rOptions)
    {
        std::pair<bool, bool> aBoundary(false, false);
        for (const auto& rOption : rOptions)
        {
            if (rOption.Name == "IsFirstPage")
                rOption.Value >>= aBoundary.first;
            else if (rOption.Name == "IsLastPage")
                rOption.Value >>= aBoundary.second;
        }
        return aBoundary;
    }

    uno::Reference<document::XDocumentProperties> SAL_CALL getDocumentProperties() override
    {
        return mxProperties;
    }

    sal_Int32 SAL_CALL getRendererCount(const uno::Any& rSelection,
                                        const uno::Sequence<beans::PropertyValue>& rOptions) override
    {
        maSelection = rSelection;
        maRenderOptions.assign(rOptions.begin(), rOptions.end());
        mbExportNotesPages = notesPassOf(rOptions);
        for (const auto& rOption : rOptions)
        {
            if (rOption.Name == "PerPageSize")
                rOption.Value >>= mbPerPageSize;
            else if (rOption.Name == "IsSkipEmptyPages")
                rOption.Value >>= mbSkipEmptyPages;
        }
        // A presentation paginates its notes pages on request, like sd does.
        return mbExportNotesPages ? notesPageCount() : mnPages;
    }

    uno::Sequence<beans::PropertyValue> SAL_CALL
    getRenderer(sal_Int32 nIndex, const uno::Any&,
                const uno::Sequence<beans::PropertyValue>& rOptions) override
    {
        maPageBoundary.push_back(pageBoundaryOf(rOptions));
        // Reporting the property for every page keeps the shape of the answer
        // the same as in sd, which always knows whether a page is hidden.
        const bool bExcluded = std::find(maExcludedPages.begin(), maExcludedPages.end(), nIndex)
                               != maExcludedPages.end();
        // The notes page of a slide is a page of its own, with its own paper; a
        // hidden slide keeps its notes page out of the export, like in sd.
        const awt::Size aSize = notesPassOf(rOptions) ? notesPageSizeOf(nIndex)
                                                      : pageSizeOf(nIndex);
        return { comphelper::makePropertyValue(u"PageSize"_ustr, aSize),
                 comphelper::makePropertyValue(u"IsExcluded"_ustr, bExcluded) };
    }

    void SAL_CALL render(sal_Int32 nIndex, const uno::Any&,
                         const uno::Sequence<beans::PropertyValue>& rOptions) override
    {
        ++mnRenderCalls;
        maRenderBoundary.push_back(pageBoundaryOf(rOptions));
        maRenderedPages.push_back(nIndex);
        maRenderedNotes.push_back(notesPassOf(rOptions));
        for (const auto& rOption : rOptions)
            if (rOption.Name == "ExportHiddenSlides")
                rOption.Value >>= mbExportHiddenSlides;
        // Draw part of the page before anything can go wrong, so that a failed
        // page already holds recorded drawing operations.
        if (std::find(maEmptyPages.begin(), maEmptyPages.end(), nIndex) == maEmptyPages.end())
            draw(rOptions, nIndex);
        if (mbRecordNavigation)
            recordNavigation(rOptions);
        if (nIndex + 1 == mnCancelPage && maOnRender)
            maOnRender();
        if (nIndex + 1 == mnFailPage)
            throw uno::RuntimeException(u"renderer failure of page "_ustr
                                            + OUString::number(nIndex + 1),
                                        nullptr);
    }

    void SAL_CALL dispose() override {}
    void SAL_CALL addEventListener(const uno::Reference<lang::XEventListener>&) override {}
    void SAL_CALL removeEventListener(const uno::Reference<lang::XEventListener>&) override {}

private:
    void draw(const uno::Sequence<beans::PropertyValue>& rOptions, sal_Int32 nIndex)
    {
        for (const auto& rOption : rOptions)
        {
            if (rOption.Name != "RenderDevice")
                continue;
            uno::Reference<awt::XDevice> xDevice;
            rOption.Value >>= xDevice;
            if (!xDevice.is())
                continue;
            uno::Reference<awt::XGraphics> xGraphics = xDevice->createGraphics();
            if (!xGraphics.is())
                continue;
            xGraphics->setFillColor(sal_Int32(0xff0000) + nIndex);
            xGraphics->setLineColor(sal_Int32(0x0000ff));
            xGraphics->drawRect(1000, 1000, 4000, 3000);
            xGraphics->drawLine(1000, 5000, 9000, 5000);
        }
    }

    /// Records navigation data the way a text document does: a heading and a link
    /// per page, numbered by the position of the page in the page set of the
    /// output (SwEnhancedPDFExportHelper numbers the pages of a text document with
    /// the PageRange enumeration of the export, not with the renderer index).
    void recordNavigation(const uno::Sequence<beans::PropertyValue>& rOptions)
    {
        vcl::PDFExtOutDevData* pData = nullptr;
        for (const auto& rOption : rOptions)
        {
            uno::Reference<awt::XDevice> xDevice;
            if (rOption.Name != "RenderDevice" || !(rOption.Value >>= xDevice) || !xDevice.is())
                continue;
            if (OutputDevice* pDevice = VCLUnoHelper::GetOutputDevice(xDevice))
                pData = dynamic_cast<vcl::PDFExtOutDevData*>(pDevice->GetExtOutDevData());
            break;
        }
        if (!pData)
            return;
        const sal_Int32 nRecordedPage = mnNavigationPages++;
        maRecordedNavigationPages.push_back(nRecordedPage);
        const tools::Rectangle aRect(Point(1000, 1000), Size(4000, 1000));
        const sal_Int32 nDest = pData->CreateDest(aRect, nRecordedPage);
        pData->CreateOutlineItem(-1, u"Heading "_ustr + OUString::number(nRecordedPage + 1),
                                 nDest);
        const sal_Int32 nLink = pData->CreateLink(aRect, u""_ustr, nRecordedPage);
        pData->SetLinkURL(nLink, u"https://example.org/page"_ustr
                                    + OUString::number(nRecordedPage + 1));
        // The drawinglayer records the link of a URL field without a page number:
        // the page the device is drawing is the one the recording names.
        const sal_Int32 nCurrentLink = pData->CreateLink(aRect, u""_ustr);
        pData->SetLinkURL(nCurrentLink, u"https://example.org/current"_ustr
                                            + OUString::number(nRecordedPage + 1));
    }

    sal_Int32 mnPages;
    sal_Int32 mnFailPage;
    sal_Int32 mnCancelPage;
    /// Number of pages the renderer recorded navigation data for.
    sal_Int32 mnNavigationPages = 0;
};

/** The controller of a view: the export only needs it to hand it to Calc as the
    "View" render option, which reads the selected sheet tabs from it. */
class MockController final
    : public cppu::WeakImplHelper<frame::XController, sheet::XSelectedSheetsSupplier>
{
public:
    uno::Sequence<sal_Int32> maSelectedSheets{ 1 };

    void SAL_CALL attachFrame(const uno::Reference<frame::XFrame>&) override {}
    sal_Bool SAL_CALL attachModel(const uno::Reference<frame::XModel>&) override { return true; }
    sal_Bool SAL_CALL suspend(sal_Bool) override { return false; }
    uno::Any SAL_CALL getViewData() override { return uno::Any(); }
    void SAL_CALL restoreViewData(const uno::Any&) override {}
    uno::Reference<frame::XModel> SAL_CALL getModel() override { return {}; }
    uno::Reference<frame::XFrame> SAL_CALL getFrame() override { return {}; }
    void SAL_CALL dispose() override {}
    void SAL_CALL addEventListener(const uno::Reference<lang::XEventListener>&) override {}
    void SAL_CALL removeEventListener(const uno::Reference<lang::XEventListener>&) override {}
    uno::Sequence<sal_Int32> SAL_CALL getSelectedSheets() override { return maSelectedSheets; }
};

struct Export
{
    rtl::Reference<filter::ofd::ExportFilter> xFilter;
    uno::Reference<document::XFilter> xFilterInterface;
    OUString aTargetURL;
};

/// Runs the export filter over a mock document.
class ExportFilterTest : public test::BootstrapFixture
{
public:
    void testRenderFailureKeepsExistingTarget();
    void testRenderFailureCreatesNoTarget();
    void testRenderFailureDeliversNothingToStream();
    void testCancelDuringLastPage();
    void testCancelAfterPackageBeforeDelivery();
    void testRetryAfterCancel();
    void testSuccessfulExportThroughStream();
    void testStreamFailureAfterWriteIsADeliveryFailure();
    void testStreamFailureInWriteIsADeliveryFailure();
    void testRetryAfterStreamFailure();
    void testPackageFailureDeliversNothingToStream();
    void testCancelDeliversNothingToStream();
    void testDeliveryFailureKeepsExistingTarget();
    void testHiddenPageIsSkippedByDefault();
    void testHiddenPageExportedOnRequest();
    void testAllPagesHiddenCreatesNoTarget();
    void testDocumentIsTheDefaultSelection();
    void testSelectionIsForwarded();
    void testDocumentMetadataIsExported();
    void testKeywordsAreExportedAsAList();
    void testEmptyMetadataWritesNoNodes();
    void testRepeatedExportKeepsDocId();
    void testPerPageSizeAndPageBoundaryOptions();
    void testDefaultExportForwardsNoPrintOptions();
    void testCalcPrintOptionsAreForwarded();
    void testPrintOptionOfAWrongTypeIsIgnored();
    void testPageRangeEnablesThePageChoice();
    void testTextDocumentPageRangeSelectsThePages();
    void testTextDocumentPageRangeKeepsTheNavigationOnItsPage();
    void testPageRangeIsLeftToTheModuleThatAppliesIt();
    void testPageRangeWithoutPagesCreatesNoTarget();
    void testNotesPagesAreAppended();
    void testNotesOnlyPages();
    void testNotesPagesOfHiddenSlidesAreSkipped();
    void testNotesPagesNeedAPresentation();
    void testCommandLineFilterOptionsAreRead();

    CPPUNIT_TEST_SUITE(ExportFilterTest);
    CPPUNIT_TEST(testRenderFailureKeepsExistingTarget);
    CPPUNIT_TEST(testRenderFailureCreatesNoTarget);
    CPPUNIT_TEST(testRenderFailureDeliversNothingToStream);
    CPPUNIT_TEST(testCancelDuringLastPage);
    CPPUNIT_TEST(testCancelAfterPackageBeforeDelivery);
    CPPUNIT_TEST(testRetryAfterCancel);
    CPPUNIT_TEST(testSuccessfulExportThroughStream);
    CPPUNIT_TEST(testStreamFailureAfterWriteIsADeliveryFailure);
    CPPUNIT_TEST(testStreamFailureInWriteIsADeliveryFailure);
    CPPUNIT_TEST(testRetryAfterStreamFailure);
    CPPUNIT_TEST(testPackageFailureDeliversNothingToStream);
    CPPUNIT_TEST(testCancelDeliversNothingToStream);
    CPPUNIT_TEST(testDeliveryFailureKeepsExistingTarget);
    CPPUNIT_TEST(testHiddenPageIsSkippedByDefault);
    CPPUNIT_TEST(testHiddenPageExportedOnRequest);
    CPPUNIT_TEST(testAllPagesHiddenCreatesNoTarget);
    CPPUNIT_TEST(testDocumentIsTheDefaultSelection);
    CPPUNIT_TEST(testSelectionIsForwarded);
    CPPUNIT_TEST(testDocumentMetadataIsExported);
    CPPUNIT_TEST(testKeywordsAreExportedAsAList);
    CPPUNIT_TEST(testEmptyMetadataWritesNoNodes);
    CPPUNIT_TEST(testRepeatedExportKeepsDocId);
    CPPUNIT_TEST(testPerPageSizeAndPageBoundaryOptions);
    CPPUNIT_TEST(testDefaultExportForwardsNoPrintOptions);
    CPPUNIT_TEST(testCalcPrintOptionsAreForwarded);
    CPPUNIT_TEST(testPrintOptionOfAWrongTypeIsIgnored);
    CPPUNIT_TEST(testPageRangeEnablesThePageChoice);
    CPPUNIT_TEST(testTextDocumentPageRangeSelectsThePages);
    CPPUNIT_TEST(testTextDocumentPageRangeKeepsTheNavigationOnItsPage);
    CPPUNIT_TEST(testPageRangeIsLeftToTheModuleThatAppliesIt);
    CPPUNIT_TEST(testPageRangeWithoutPagesCreatesNoTarget);
    CPPUNIT_TEST(testNotesPagesAreAppended);
    CPPUNIT_TEST(testNotesOnlyPages);
    CPPUNIT_TEST(testNotesPagesOfHiddenSlidesAreSkipped);
    CPPUNIT_TEST(testNotesPagesNeedAPresentation);
    CPPUNIT_TEST(testCommandLineFilterOptionsAreRead);
    CPPUNIT_TEST_SUITE_END();

private:
    static uno::Sequence<beans::PropertyValue>
    descriptor(const OUString& rTargetURL,
               const uno::Reference<io::XOutputStream>& xStream = nullptr,
               const uno::Reference<task::XStatusIndicator>& xIndicator = nullptr);
};

uno::Sequence<beans::PropertyValue>
ExportFilterTest::descriptor(const OUString& rTargetURL,
                             const uno::Reference<io::XOutputStream>& xStream,
                             const uno::Reference<task::XStatusIndicator>& xIndicator)
{
    std::vector<beans::PropertyValue> aDescriptor{
        comphelper::makePropertyValue(u"FileName"_ustr, rTargetURL),
    };
    if (xStream.is())
        aDescriptor.push_back(comphelper::makePropertyValue(u"OutputStream"_ustr, xStream));
    if (xIndicator.is())
        aDescriptor.push_back(comphelper::makePropertyValue(u"StatusIndicator"_ustr, xIndicator));
    return comphelper::containerToSequence(aDescriptor);
}

void ExportFilterTest::testRenderFailureKeepsExistingTarget()
{
    utl::TempFileNamed aTarget;
    aTarget.EnableKillingFile();
    const std::string aOriginal("\x50\x4b\x03\x04previous target content");
    {
        SvFileStream aStream(aTarget.GetURL(), StreamMode::WRITE | StreamMode::TRUNC);
        aStream.WriteBytes(aOriginal.data(), aOriginal.size());
    }

    uno::Reference<view::XRenderable> xDocument(new MockRenderable(2, 2, -1));
    rtl::Reference<filter::ofd::ExportFilter> xFilter(
        new filter::ofd::ExportFilter(m_xContext));
    xFilter->setSourceDocument(uno::Reference<lang::XComponent>(xDocument, uno::UNO_QUERY));

    // The second page records part of its content and then throws.
    CPPUNIT_ASSERT(!xFilter->filter(descriptor(aTarget.GetURL())));
    CPPUNIT_ASSERT_EQUAL(u"page-render"_ustr, xFilter->getFailureStage());
    CPPUNIT_ASSERT_EQUAL(sal_Int32(2), xFilter->getFailurePage());
    CPPUNIT_ASSERT(!xFilter->getFailureMessage().isEmpty());

    // The already existing target is handed back byte for byte.
    CPPUNIT_ASSERT_EQUAL(aOriginal, readFileBytes(aTarget.GetURL()));
}

void ExportFilterTest::testRenderFailureCreatesNoTarget()
{
    utl::TempFileNamed aTarget;
    aTarget.EnableKillingFile();
    const OUString aURL = aTarget.GetURL();
    // Make sure the file does not exist before the export.
    CPPUNIT_ASSERT_EQUAL(osl::File::E_None, osl::File::remove(aURL));
    CPPUNIT_ASSERT(readFileBytes(aURL).empty());

    uno::Reference<view::XRenderable> xDocument(new MockRenderable(1, 1, -1));
    rtl::Reference<filter::ofd::ExportFilter> xFilter(
        new filter::ofd::ExportFilter(m_xContext));
    xFilter->setSourceDocument(uno::Reference<lang::XComponent>(xDocument, uno::UNO_QUERY));

    CPPUNIT_ASSERT(!xFilter->filter(descriptor(aURL)));
    CPPUNIT_ASSERT_EQUAL(u"page-render"_ustr, xFilter->getFailureStage());
    CPPUNIT_ASSERT_EQUAL(sal_Int32(1), xFilter->getFailurePage());

    // A failed export must not create the target.
    SvFileStream aStream(aURL, StreamMode::READ);
    CPPUNIT_ASSERT(!aStream.IsOpen());
}

void ExportFilterTest::testRenderFailureDeliversNothingToStream()
{
    uno::Reference<view::XRenderable> xDocument(new MockRenderable(2, 2, -1));
    rtl::Reference<filter::ofd::ExportFilter> xFilter(
        new filter::ofd::ExportFilter(m_xContext));
    xFilter->setSourceDocument(uno::Reference<lang::XComponent>(xDocument, uno::UNO_QUERY));

    rtl::Reference<MemoryStream> xStream(new MemoryStream);
    CPPUNIT_ASSERT(!xFilter->filter(
        descriptor(u"file:///nonexistent/ofd-export.ofd"_ustr, xStream.get())));
    CPPUNIT_ASSERT_EQUAL(u"page-render"_ustr, xFilter->getFailureStage());
    // Nothing may reach the temporary medium of SfxObjectShell::ExportTo.
    CPPUNIT_ASSERT(xStream->maContent.empty());
}

void ExportFilterTest::testCancelDuringLastPage()
{
    utl::TempFileNamed aTarget;
    aTarget.EnableKillingFile();
    const std::string aOriginal("keep me");
    {
        SvFileStream aStream(aTarget.GetURL(), StreamMode::WRITE | StreamMode::TRUNC);
        aStream.WriteBytes(aOriginal.data(), aOriginal.size());
    }

    rtl::Reference<MockRenderable> xDocument(new MockRenderable(2, -1, 2));
    rtl::Reference<filter::ofd::ExportFilter> xFilter(
        new filter::ofd::ExportFilter(m_xContext));
    xFilter->setSourceDocument(uno::Reference<lang::XComponent>(xDocument.get()));

    // The last page asks for a cancellation after it has drawn its content.
    xDocument->maOnRender = [&xFilter] { xFilter->cancel(); };

    CPPUNIT_ASSERT(!xFilter->filter(descriptor(aTarget.GetURL())));
    CPPUNIT_ASSERT_EQUAL(u"cancel"_ustr, xFilter->getFailureStage());
    // The page was rendered and mapped completely; the cancellation still wins.
    CPPUNIT_ASSERT_EQUAL(sal_Int32(2), xFilter->getFailurePage());
    CPPUNIT_ASSERT_EQUAL(aOriginal, readFileBytes(aTarget.GetURL()));
}

void ExportFilterTest::testCancelAfterPackageBeforeDelivery()
{
    utl::TempFileNamed aTarget;
    aTarget.EnableKillingFile();
    const std::string aOriginal("previous package");
    {
        SvFileStream aStream(aTarget.GetURL(), StreamMode::WRITE | StreamMode::TRUNC);
        aStream.WriteBytes(aOriginal.data(), aOriginal.size());
    }

    rtl::Reference<MockRenderable> xDocument(new MockRenderable(2, -1, -1));
    rtl::Reference<filter::ofd::ExportFilter> xFilter(
        new filter::ofd::ExportFilter(m_xContext));
    xFilter->setSourceDocument(uno::Reference<lang::XComponent>(xDocument.get()));

    // sfx2 closes the progress indicator when the pages are done; a cancel that
    // arrives at that point is still before the delivery of the package.
    rtl::Reference<MockStatusIndicator> xIndicator(new MockStatusIndicator);
    xIndicator->maOnEnd = [&xFilter] { xFilter->cancel(); };

    CPPUNIT_ASSERT(
        !xFilter->filter(descriptor(aTarget.GetURL(), nullptr, xIndicator.get())));
    CPPUNIT_ASSERT_EQUAL(u"cancel"_ustr, xFilter->getFailureStage());
    CPPUNIT_ASSERT_EQUAL(sal_Int32(2), xFilter->getFailurePage());
    CPPUNIT_ASSERT(xIndicator->mbEnded);
    CPPUNIT_ASSERT_EQUAL(aOriginal, readFileBytes(aTarget.GetURL()));
}

void ExportFilterTest::testRetryAfterCancel()
{
    utl::TempFileNamed aTarget;
    aTarget.EnableKillingFile();
    const OUString aURL = aTarget.GetURL();
    CPPUNIT_ASSERT_EQUAL(osl::File::E_None, osl::File::remove(aURL));

    rtl::Reference<MockRenderable> xDocument(new MockRenderable(2, -1, 2));
    rtl::Reference<filter::ofd::ExportFilter> xFilter(
        new filter::ofd::ExportFilter(m_xContext));
    xFilter->setSourceDocument(uno::Reference<lang::XComponent>(xDocument.get()));
    xDocument->maOnRender = [&xFilter] { xFilter->cancel(); };

    CPPUNIT_ASSERT(!xFilter->filter(descriptor(aURL)));
    CPPUNIT_ASSERT_EQUAL(u"cancel"_ustr, xFilter->getFailureStage());
    CPPUNIT_ASSERT(readFileBytes(aURL).empty());

    // A second export through the same filter instance starts without the
    // cancellation of the first one.
    rtl::Reference<MockRenderable> xSecondDocument(new MockRenderable(2, -1, -1));
    xFilter->setSourceDocument(uno::Reference<lang::XComponent>(xSecondDocument.get()));
    CPPUNIT_ASSERT(xFilter->filter(descriptor(aURL)));
    CPPUNIT_ASSERT(xFilter->getFailureStage().isEmpty());

    const std::string aContent = readFileBytes(aURL);
    CPPUNIT_ASSERT(aContent.compare(0, 4, "PK\x03\x04") == 0);
    CPPUNIT_ASSERT(aContent.find("Doc_0/Pages/Page_1/Content.xml") != std::string::npos);
}

void ExportFilterTest::testSuccessfulExportThroughStream()
{
    rtl::Reference<MockRenderable> xDocument(new MockRenderable(2, -1, -1));
    rtl::Reference<filter::ofd::ExportFilter> xFilter(
        new filter::ofd::ExportFilter(m_xContext));
    xFilter->setSourceDocument(uno::Reference<lang::XComponent>(xDocument.get()));

    rtl::Reference<MemoryStream> xStream(new MemoryStream);
    rtl::Reference<MockStatusIndicator> xIndicator(new MockStatusIndicator);
    CPPUNIT_ASSERT(xFilter->filter(
        descriptor(u"file:///nonexistent/ofd-export.ofd"_ustr, xStream.get(), xIndicator.get())));
    CPPUNIT_ASSERT(xIndicator->mbEnded);
    CPPUNIT_ASSERT_EQUAL(sal_Int32(1), xIndicator->mnStarted);
    CPPUNIT_ASSERT_EQUAL(sal_Int32(2), xIndicator->mnLastValue);
    CPPUNIT_ASSERT_EQUAL(sal_Int32(2), xDocument->mnRenderCalls);

    // The stream receives the complete package at once.
    const std::string aContent(reinterpret_cast<const char*>(xStream->maContent.data()),
                               xStream->maContent.size());
    CPPUNIT_ASSERT(aContent.compare(0, 4, "PK\x03\x04") == 0);
    CPPUNIT_ASSERT(aContent.find("Doc_0/Pages/Page_0/Content.xml") != std::string::npos);
    CPPUNIT_ASSERT(aContent.find("Doc_0/Pages/Page_1/Content.xml") != std::string::npos);
}

void ExportFilterTest::testStreamFailureAfterWriteIsADeliveryFailure()
{
    rtl::Reference<MockRenderable> xDocument(new MockRenderable(2, -1, -1));
    rtl::Reference<filter::ofd::ExportFilter> xFilter(new filter::ofd::ExportFilter(m_xContext));
    xFilter->setSourceDocument(uno::Reference<lang::XComponent>(xDocument.get()));

    rtl::Reference<FailingFlushStream> xStream(new FailingFlushStream);
    CPPUNIT_ASSERT(!xFilter->filter(
        descriptor(u"file:///nonexistent/ofd-export.ofd"_ustr, xStream.get())));
    // The package could be built, only the delivery to the stream failed.
    CPPUNIT_ASSERT_EQUAL(u"delivery"_ustr, xFilter->getFailureStage());
    CPPUNIT_ASSERT_EQUAL(sal_Int32(0), xFilter->getFailurePage());
    CPPUNIT_ASSERT(xFilter->getFailureMessage().indexOf(u"discard"_ustr) != -1);
    // The stream of the caller already received the whole package; a caller that
    // cannot roll it back has to discard it.
    CPPUNIT_ASSERT(!xStream->maContent.empty());
    const std::string aContent(reinterpret_cast<const char*>(xStream->maContent.data()),
                               xStream->maContent.size());
    CPPUNIT_ASSERT(aContent.compare(0, 4, "PK\x03\x04") == 0);
}

void ExportFilterTest::testStreamFailureInWriteIsADeliveryFailure()
{
    rtl::Reference<MockRenderable> xDocument(new MockRenderable(1, -1, -1));
    rtl::Reference<filter::ofd::ExportFilter> xFilter(new filter::ofd::ExportFilter(m_xContext));
    xFilter->setSourceDocument(uno::Reference<lang::XComponent>(xDocument.get()));

    rtl::Reference<FailingWriteStream> xStream(new FailingWriteStream);
    CPPUNIT_ASSERT(!xFilter->filter(
        descriptor(u"file:///nonexistent/ofd-export.ofd"_ustr, xStream.get())));
    CPPUNIT_ASSERT_EQUAL(u"delivery"_ustr, xFilter->getFailureStage());
    CPPUNIT_ASSERT(!xFilter->getFailureMessage().isEmpty());
}

void ExportFilterTest::testRetryAfterStreamFailure()
{
    rtl::Reference<MockRenderable> xDocument(new MockRenderable(1, -1, -1));
    rtl::Reference<filter::ofd::ExportFilter> xFilter(new filter::ofd::ExportFilter(m_xContext));
    xFilter->setSourceDocument(uno::Reference<lang::XComponent>(xDocument.get()));

    rtl::Reference<FailingFlushStream> xFailing(new FailingFlushStream);
    CPPUNIT_ASSERT(!xFilter->filter(
        descriptor(u"file:///nonexistent/ofd-export.ofd"_ustr, xFailing.get())));
    CPPUNIT_ASSERT_EQUAL(u"delivery"_ustr, xFilter->getFailureStage());

    // The same filter instance can deliver the next export.
    rtl::Reference<MemoryStream> xStream(new MemoryStream);
    CPPUNIT_ASSERT(xFilter->filter(
        descriptor(u"file:///nonexistent/ofd-export.ofd"_ustr, xStream.get())));
    CPPUNIT_ASSERT(xFilter->getFailureStage().isEmpty());
    const std::string aContent(reinterpret_cast<const char*>(xStream->maContent.data()),
                               xStream->maContent.size());
    CPPUNIT_ASSERT(aContent.find("Doc_0/Pages/Page_0/Content.xml") != std::string::npos);
}

void ExportFilterTest::testPackageFailureDeliversNothingToStream()
{
    rtl::Reference<MockRenderable> xDocument(new MockRenderable(2, -1, -1));
    rtl::Reference<filter::ofd::ExportFilter> xFilter(new filter::ofd::ExportFilter(m_xContext));
    xFilter->setSourceDocument(uno::Reference<lang::XComponent>(xDocument.get()));

    static constexpr OUString sVar(u"LO_OFD_FAIL_EXPORT"_ustr);
    CPPUNIT_ASSERT_EQUAL(osl_Process_E_None,
                         osl_setEnvironment(sVar.pData, u"1"_ustr.pData));
    comphelper::ScopeGuard aEnvGuard([] { osl_clearEnvironment(sVar.pData); });

    rtl::Reference<MemoryStream> xStream(new MemoryStream);
    CPPUNIT_ASSERT(!xFilter->filter(
        descriptor(u"file:///nonexistent/ofd-export.ofd"_ustr, xStream.get())));
    CPPUNIT_ASSERT_EQUAL(u"package"_ustr, xFilter->getFailureStage());
    // A packaging failure happens before the commit point of the delivery.
    CPPUNIT_ASSERT(xStream->maContent.empty());
}

void ExportFilterTest::testCancelDeliversNothingToStream()
{
    rtl::Reference<MockRenderable> xDocument(new MockRenderable(2, -1, 2));
    rtl::Reference<filter::ofd::ExportFilter> xFilter(new filter::ofd::ExportFilter(m_xContext));
    xFilter->setSourceDocument(uno::Reference<lang::XComponent>(xDocument.get()));
    xDocument->maOnRender = [&xFilter] { xFilter->cancel(); };

    rtl::Reference<MemoryStream> xStream(new MemoryStream);
    CPPUNIT_ASSERT(!xFilter->filter(
        descriptor(u"file:///nonexistent/ofd-export.ofd"_ustr, xStream.get())));
    CPPUNIT_ASSERT_EQUAL(u"cancel"_ustr, xFilter->getFailureStage());
    CPPUNIT_ASSERT(xStream->maContent.empty());
}

void ExportFilterTest::testDeliveryFailureKeepsExistingTarget()
{
    utl::TempFileNamed aDirectory;
    aDirectory.EnableKillingFile();
    // A target inside a directory that does not exist: the package is complete,
    // the replacement of the target fails and the existing target stays.
    const OUString aURL = aDirectory.GetURL() + u"/missing/ofd-export.ofd"_ustr;

    rtl::Reference<MockRenderable> xDocument(new MockRenderable(1, -1, -1));
    rtl::Reference<filter::ofd::ExportFilter> xFilter(new filter::ofd::ExportFilter(m_xContext));
    xFilter->setSourceDocument(uno::Reference<lang::XComponent>(xDocument.get()));

    CPPUNIT_ASSERT(!xFilter->filter(descriptor(aURL)));
    CPPUNIT_ASSERT_EQUAL(u"delivery"_ustr, xFilter->getFailureStage());
    CPPUNIT_ASSERT(xFilter->getFailureMessage().indexOf(u"missing"_ustr) != -1);
    CPPUNIT_ASSERT(readFileBytes(aURL).empty());
}

void ExportFilterTest::testHiddenPageIsSkippedByDefault()
{
    utl::TempFileNamed aTarget;
    aTarget.EnableKillingFile();
    const OUString aURL = aTarget.GetURL();

    // Three renderers, the second one is a hidden slide.
    rtl::Reference<MockRenderable> xDocument(new MockRenderable(3, -1, -1));
    xDocument->maExcludedPages = { 1 };
    rtl::Reference<filter::ofd::ExportFilter> xFilter(new filter::ofd::ExportFilter(m_xContext));
    xFilter->setSourceDocument(uno::Reference<lang::XComponent>(xDocument.get()));

    CPPUNIT_ASSERT(xFilter->filter(descriptor(aURL)));
    // The hidden page is not even rendered.
    CPPUNIT_ASSERT(xDocument->maRenderedPages == std::vector<sal_Int32>({ 0, 2 }));
    CPPUNIT_ASSERT(!xDocument->mbExportHiddenSlides);

    std::string aZip;
    CPPUNIT_ASSERT(ofdtest::readAll(aURL, aZip));
    std::string aContent;
    // Two pages: the third renderer becomes the second page of the package.
    CPPUNIT_ASSERT(ofdtest::readEntry(aZip, "Doc_0/Pages/Page_1/Content.xml", aContent));
    CPPUNIT_ASSERT(!ofdtest::readEntry(aZip, "Doc_0/Pages/Page_2/Content.xml", aContent));
}

void ExportFilterTest::testHiddenPageExportedOnRequest()
{
    utl::TempFileNamed aTarget;
    aTarget.EnableKillingFile();

    rtl::Reference<MockRenderable> xDocument(new MockRenderable(3, -1, -1));
    xDocument->maExcludedPages = { 1 };
    rtl::Reference<filter::ofd::ExportFilter> xFilter(new filter::ofd::ExportFilter(m_xContext));
    xFilter->setSourceDocument(uno::Reference<lang::XComponent>(xDocument.get()));

    std::vector<beans::PropertyValue> aDescriptor{
        comphelper::makePropertyValue(u"FileName"_ustr, aTarget.GetURL()),
        comphelper::makePropertyValue(u"ExportHiddenSlides"_ustr, true),
    };
    CPPUNIT_ASSERT(xFilter->filter(comphelper::containerToSequence(aDescriptor)));
    // Every page is rendered, in the order of the document.
    CPPUNIT_ASSERT(xDocument->maRenderedPages == std::vector<sal_Int32>({ 0, 1, 2 }));
    // The renderer is told to draw the hidden page as well.
    CPPUNIT_ASSERT(xDocument->mbExportHiddenSlides);

    std::string aZip;
    CPPUNIT_ASSERT(ofdtest::readAll(aTarget.GetURL(), aZip));
    std::string aContent;
    CPPUNIT_ASSERT(ofdtest::readEntry(aZip, "Doc_0/Pages/Page_2/Content.xml", aContent));
    CPPUNIT_ASSERT(!ofdtest::readEntry(aZip, "Doc_0/Pages/Page_3/Content.xml", aContent));
}

void ExportFilterTest::testAllPagesHiddenCreatesNoTarget()
{
    utl::TempFileNamed aTarget;
    aTarget.EnableKillingFile();
    const OUString aURL = aTarget.GetURL();
    CPPUNIT_ASSERT_EQUAL(osl::File::E_None, osl::File::remove(aURL));

    rtl::Reference<MockRenderable> xDocument(new MockRenderable(2, -1, -1));
    xDocument->maExcludedPages = { 0, 1 };
    rtl::Reference<filter::ofd::ExportFilter> xFilter(new filter::ofd::ExportFilter(m_xContext));
    xFilter->setSourceDocument(uno::Reference<lang::XComponent>(xDocument.get()));

    // A package without pages would not be a valid OFD, so the export fails and
    // writes nothing instead of an unreadable document.
    CPPUNIT_ASSERT(!xFilter->filter(descriptor(aURL)));
    CPPUNIT_ASSERT_EQUAL(u"page-count"_ustr, xFilter->getFailureStage());
    CPPUNIT_ASSERT(readFileBytes(aURL).empty());
    CPPUNIT_ASSERT(xDocument->maRenderedPages.empty());
}

void ExportFilterTest::testDocumentIsTheDefaultSelection()
{
    utl::TempFileNamed aTarget;
    aTarget.EnableKillingFile();

    rtl::Reference<MockRenderable> xDocument(new MockRenderable(1, -1, -1));
    rtl::Reference<filter::ofd::ExportFilter> xFilter(new filter::ofd::ExportFilter(m_xContext));
    xFilter->setSourceDocument(uno::Reference<lang::XComponent>(xDocument.get()));

    // Without an explicit selection the whole document is paginated, which is
    // what every module expects and what the PDF export does.
    CPPUNIT_ASSERT(xFilter->filter(descriptor(aTarget.GetURL())));
    uno::Reference<view::XRenderable> xSelection;
    CPPUNIT_ASSERT(xDocument->maSelection >>= xSelection);
    CPPUNIT_ASSERT(xSelection == uno::Reference<view::XRenderable>(xDocument.get()));
}

void ExportFilterTest::testSelectionIsForwarded()
{
    utl::TempFileNamed aTarget;
    aTarget.EnableKillingFile();

    rtl::Reference<MockRenderable> xDocument(new MockRenderable(2, -1, -1));
    rtl::Reference<filter::ofd::ExportFilter> xFilter(new filter::ofd::ExportFilter(m_xContext));
    xFilter->setSourceDocument(uno::Reference<lang::XComponent>(xDocument.get()));

    // A cell range object of a spreadsheet is an arbitrary UNO object for the
    // filter: it only has to reach the pagination.  A string stands in for it.
    std::vector<beans::PropertyValue> aFilterData{
        comphelper::makePropertyValue(u"Selection"_ustr, uno::Any(u"calc-selection"_ustr)),
    };
    std::vector<beans::PropertyValue> aDescriptor{
        comphelper::makePropertyValue(u"FileName"_ustr, aTarget.GetURL()),
        comphelper::makePropertyValue(u"FilterData"_ustr,
                                      comphelper::containerToSequence(aFilterData)),
    };
    CPPUNIT_ASSERT(xFilter->filter(comphelper::containerToSequence(aDescriptor)));

    OUString aSelection;
    CPPUNIT_ASSERT(xDocument->maSelection >>= aSelection);
    CPPUNIT_ASSERT_EQUAL(u"calc-selection"_ustr, aSelection);
    CPPUNIT_ASSERT(!readFileBytes(aTarget.GetURL()).empty());
}

void ExportFilterTest::testDocumentMetadataIsExported()
{
    // The DocInfo of OFD.xml carries the properties of the document, the same
    // way the PDF export writes its document information.
    utl::TempFileNamed aTarget;
    aTarget.EnableKillingFile();

    rtl::Reference<MockDocumentProperties> xProperties(new MockDocumentProperties);
    xProperties->maTitle = u"OFD \u5143\u6570\u636e"_ustr;
    xProperties->maAuthor = u"LoongOffice QA"_ustr;
    xProperties->maSubject = u"C8 metadata"_ustr;
    xProperties->maKeywords = { u"ofd"_ustr, u"metadata"_ustr };

    rtl::Reference<MockRenderable> xDocument(new MockRenderable(1, -1, -1));
    xDocument->mxProperties = xProperties.get();
    rtl::Reference<filter::ofd::ExportFilter> xFilter(new filter::ofd::ExportFilter(m_xContext));
    xFilter->setSourceDocument(uno::Reference<lang::XComponent>(xDocument.get()));

    CPPUNIT_ASSERT(xFilter->filter(descriptor(aTarget.GetURL())));

    std::string aZip;
    CPPUNIT_ASSERT(ofdtest::readAll(aTarget.GetURL(), aZip));
    std::string aOfdXml;
    CPPUNIT_ASSERT(ofdtest::readEntry(aZip, "OFD.xml", aOfdXml));
    CPPUNIT_ASSERT_EQUAL(std::string("OFD \u5143\u6570\u636e"), ofdtest::elementText(aOfdXml, "Title"));
    CPPUNIT_ASSERT_EQUAL(std::string("LoongOffice QA"), ofdtest::elementText(aOfdXml, "Author"));
    CPPUNIT_ASSERT_EQUAL(std::string("C8 metadata"), ofdtest::elementText(aOfdXml, "Subject"));
    // The keywords are a list: one Keyword node per keyword of the document.
    const std::vector<std::string> aKeywords = ofdtest::elementTexts(aOfdXml, "Keyword");
    CPPUNIT_ASSERT_EQUAL(size_t(2), aKeywords.size());
    CPPUNIT_ASSERT_EQUAL(std::string("ofd"), aKeywords[0]);
    CPPUNIT_ASSERT_EQUAL(std::string("metadata"), aKeywords[1]);
    CPPUNIT_ASSERT_EQUAL(std::string("LoongOffice"), ofdtest::elementText(aOfdXml, "Creator"));
    CPPUNIT_ASSERT(ofdtest::isDocId(ofdtest::elementText(aOfdXml, "DocID")));
}

void ExportFilterTest::testKeywordsAreExportedAsAList()
{
    // A keyword that contains a comma is a single keyword, not two of them: only
    // the list the document carries decides where a keyword ends, so the XML of
    // ["a, b"] and of ["a", "b"] differs (and so does their content derived
    // DocID).
    auto ofdXmlOf = [this](const uno::Sequence<OUString>& rKeywords) {
        utl::TempFileNamed aTarget;
        aTarget.EnableKillingFile();
        rtl::Reference<MockDocumentProperties> xProperties(new MockDocumentProperties);
        xProperties->maKeywords = rKeywords;
        rtl::Reference<MockRenderable> xDocument(new MockRenderable(1, -1, -1));
        xDocument->mxProperties = xProperties.get();
        rtl::Reference<filter::ofd::ExportFilter> xFilter(
            new filter::ofd::ExportFilter(m_xContext));
        xFilter->setSourceDocument(uno::Reference<lang::XComponent>(xDocument.get()));
        CPPUNIT_ASSERT(xFilter->filter(descriptor(aTarget.GetURL())));

        std::string aZip;
        CPPUNIT_ASSERT(ofdtest::readAll(aTarget.GetURL(), aZip));
        std::string aOfdXml;
        CPPUNIT_ASSERT(ofdtest::readEntry(aZip, "OFD.xml", aOfdXml));
        return aOfdXml;
    };

    // Special characters stay inside their keyword and are escaped.
    {
        const std::string aXml = ofdXmlOf({ u"a, b & <c>"_ustr, u"\u5173\u952e\u5b57"_ustr });
        const std::vector<std::string> aKeywords = ofdtest::elementTexts(aXml, "Keyword");
        CPPUNIT_ASSERT_EQUAL(size_t(2), aKeywords.size());
        CPPUNIT_ASSERT_EQUAL(std::string("a, b &amp; &lt;c&gt;"), aKeywords[0]);
        CPPUNIT_ASSERT_EQUAL(std::string("\u5173\u952e\u5b57"), aKeywords[1]);
    }
    // One keyword with a comma and two keywords are not the same document.
    {
        const std::string aOne = ofdXmlOf({ u"a, b"_ustr });
        const std::string aTwo = ofdXmlOf({ u"a"_ustr, u"b"_ustr });
        CPPUNIT_ASSERT_EQUAL(size_t(1), ofdtest::elementTexts(aOne, "Keyword").size());
        CPPUNIT_ASSERT_EQUAL(size_t(2), ofdtest::elementTexts(aTwo, "Keyword").size());
        const std::string aOneId = ofdtest::elementText(aOne, "DocID");
        const std::string aTwoId = ofdtest::elementText(aTwo, "DocID");
        CPPUNIT_ASSERT(ofdtest::isDocId(aOneId));
        CPPUNIT_ASSERT(ofdtest::isDocId(aTwoId));
        CPPUNIT_ASSERT(aOneId != aTwoId);
    }
    // No keywords writes no element, an empty keyword is dropped.
    {
        const std::string aNone = ofdXmlOf({});
        CPPUNIT_ASSERT(aNone.find("<ofd:Keywords>") == std::string::npos);
        const std::string aBlank = ofdXmlOf({ u"  "_ustr });
        CPPUNIT_ASSERT(aBlank.find("<ofd:Keywords>") == std::string::npos);
    }
}

void ExportFilterTest::testEmptyMetadataWritesNoNodes()
{
    // A document without properties (every mock document here) exports without
    // empty DocInfo elements and still with a valid DocID.
    utl::TempFileNamed aTarget;
    aTarget.EnableKillingFile();

    rtl::Reference<MockRenderable> xDocument(new MockRenderable(1, -1, -1));
    rtl::Reference<filter::ofd::ExportFilter> xFilter(new filter::ofd::ExportFilter(m_xContext));
    xFilter->setSourceDocument(uno::Reference<lang::XComponent>(xDocument.get()));
    CPPUNIT_ASSERT(xFilter->filter(descriptor(aTarget.GetURL())));

    std::string aZip;
    CPPUNIT_ASSERT(ofdtest::readAll(aTarget.GetURL(), aZip));
    std::string aOfdXml;
    CPPUNIT_ASSERT(ofdtest::readEntry(aZip, "OFD.xml", aOfdXml));
    CPPUNIT_ASSERT(aOfdXml.find("<ofd:Title>") == std::string::npos);
    CPPUNIT_ASSERT(aOfdXml.find("<ofd:Author>") == std::string::npos);
    CPPUNIT_ASSERT(aOfdXml.find("<ofd:Subject>") == std::string::npos);
    CPPUNIT_ASSERT(aOfdXml.find("<ofd:Keywords>") == std::string::npos);
    CPPUNIT_ASSERT(ofdtest::isDocId(ofdtest::elementText(aOfdXml, "DocID")));

    // Empty property values of a real document behave the same way.
    rtl::Reference<MockDocumentProperties> xProperties(new MockDocumentProperties);
    xProperties->maTitle = u"  "_ustr;
    rtl::Reference<MockRenderable> xSecondDocument(new MockRenderable(1, -1, -1));
    xSecondDocument->mxProperties = xProperties.get();
    xFilter->setSourceDocument(uno::Reference<lang::XComponent>(xSecondDocument.get()));
    CPPUNIT_ASSERT(xFilter->filter(descriptor(aTarget.GetURL())));

    CPPUNIT_ASSERT(ofdtest::readAll(aTarget.GetURL(), aZip));
    CPPUNIT_ASSERT(ofdtest::readEntry(aZip, "OFD.xml", aOfdXml));
    CPPUNIT_ASSERT(aOfdXml.find("<ofd:Title>") == std::string::npos);
    CPPUNIT_ASSERT(aOfdXml.find("<ofd:Author>") == std::string::npos);
}

void ExportFilterTest::testRepeatedExportKeepsDocId()
{
    // The DocID identifies the document, not the export run: exporting the same
    // document twice produces the same identifier, so a re-export remains
    // comparable part by part.
    rtl::Reference<MockDocumentProperties> xProperties(new MockDocumentProperties);
    xProperties->maTitle = u"OFD"_ustr;
    rtl::Reference<MockRenderable> xDocument(new MockRenderable(2, -1, -1));
    xDocument->mxProperties = xProperties.get();
    rtl::Reference<filter::ofd::ExportFilter> xFilter(new filter::ofd::ExportFilter(m_xContext));
    xFilter->setSourceDocument(uno::Reference<lang::XComponent>(xDocument.get()));

    auto docIdOf = [&xFilter](const OUString& rURL) {
        CPPUNIT_ASSERT(xFilter->filter(descriptor(rURL)));
        std::string aZip;
        CPPUNIT_ASSERT(ofdtest::readAll(rURL, aZip));
        std::string aOfdXml;
        CPPUNIT_ASSERT(ofdtest::readEntry(aZip, "OFD.xml", aOfdXml));
        const std::string aDocId = ofdtest::elementText(aOfdXml, "DocID");
        CPPUNIT_ASSERT(ofdtest::isDocId(aDocId));
        return aDocId;
    };

    utl::TempFileNamed aFirstTarget;
    aFirstTarget.EnableKillingFile();
    utl::TempFileNamed aSecondTarget;
    aSecondTarget.EnableKillingFile();
    const std::string aFirst = docIdOf(aFirstTarget.GetURL());
    CPPUNIT_ASSERT_EQUAL(aFirst, docIdOf(aSecondTarget.GetURL()));

    // A changed document gets a new identifier.
    xProperties->maTitle = u"OFD 2"_ustr;
    CPPUNIT_ASSERT(aFirst != docIdOf(aFirstTarget.GetURL()));
}

void ExportFilterTest::testPerPageSizeAndPageBoundaryOptions()
{
    // Writer reports the paper of each page as PageSize (SwViewShell::GetPageSize()),
    // so a document with mixed paper sizes and orientations is only exported
    // correctly when the filter asks for the page size of every renderer, keeps
    // the empty pages (a page style can insert them for left/right pages) and
    // marks the first and the last page of the export the way the PDF export
    // does.  The OFD page then carries that paper as its PhysicalBox.
    utl::TempFileNamed aTarget;
    aTarget.EnableKillingFile();

    rtl::Reference<MockRenderable> xDocument(new MockRenderable(3, -1, -1));
    xDocument->maPageSizes = { awt::Size(21000, 29700),   // A4 portrait
                               awt::Size(29700, 21000),   // A4 landscape
                               awt::Size(14800, 21000) }; // A5 portrait
    rtl::Reference<filter::ofd::ExportFilter> xFilter(new filter::ofd::ExportFilter(m_xContext));
    xFilter->setSourceDocument(uno::Reference<lang::XComponent>(xDocument.get()));
    CPPUNIT_ASSERT(xFilter->filter(descriptor(aTarget.GetURL())));

    CPPUNIT_ASSERT(xDocument->mbPerPageSize);
    CPPUNIT_ASSERT(!xDocument->mbSkipEmptyPages);
    CPPUNIT_ASSERT_EQUAL(size_t(3), xDocument->maPageBoundary.size());
    for (size_t i = 0; i < xDocument->maPageBoundary.size(); ++i)
    {
        CPPUNIT_ASSERT_EQUAL(i == 0, xDocument->maPageBoundary[i].first);
        CPPUNIT_ASSERT_EQUAL(i + 1 == xDocument->maPageBoundary.size(),
                             xDocument->maPageBoundary[i].second);
    }
    // The module receives the same flags when it draws the page: the first page
    // of the export carries IsFirstPage, the last one IsLastPage, and no other
    // page carries either.
    CPPUNIT_ASSERT_EQUAL(xDocument->maPageBoundary.size(),
                         xDocument->maRenderBoundary.size());
    for (size_t i = 0; i < xDocument->maRenderBoundary.size(); ++i)
    {
        CPPUNIT_ASSERT_EQUAL(xDocument->maPageBoundary[i].first,
                             xDocument->maRenderBoundary[i].first);
        CPPUNIT_ASSERT_EQUAL(xDocument->maPageBoundary[i].second,
                             xDocument->maRenderBoundary[i].second);
    }

    std::string aZip;
    CPPUNIT_ASSERT(ofdtest::readAll(aTarget.GetURL(), aZip));
    static const std::vector<std::string> aExpected{ "0 0 210 297", "0 0 297 210",
                                                     "0 0 148 210" };
    for (size_t i = 0; i < aExpected.size(); ++i)
    {
        std::string aContent;
        CPPUNIT_ASSERT(ofdtest::readEntry(aZip,
                                          "Doc_0/Pages/Page_" + std::to_string(i)
                                              + "/Content.xml",
                                          aContent));
        CPPUNIT_ASSERT_EQUAL(aExpected[i], ofdtest::elementText(aContent, "PhysicalBox"));
    }
}

void ExportFilterTest::testDefaultExportForwardsNoPrintOptions()
{
    // The print options of a spreadsheet are only added to the render options
    // when the caller asks for them.  Without them the pagination is the one of
    // the PDF export (all sheets, all pages), and the module sees exactly the
    // options it saw before the print options were supported, so the default
    // export is unchanged.
    utl::TempFileNamed aTarget;
    aTarget.EnableKillingFile();

    rtl::Reference<MockRenderable> xDocument(new MockRenderable(2, -1, -1));
    rtl::Reference<filter::ofd::ExportFilter> xFilter(new filter::ofd::ExportFilter(m_xContext));
    xFilter->setSourceDocument(uno::Reference<lang::XComponent>(xDocument.get()));
    CPPUNIT_ASSERT(xFilter->filter(descriptor(aTarget.GetURL())));

    for (std::u16string_view aName : { u"PrintContent", u"PrintRange", u"PageRange", u"EvenOdd",
                                       u"SinglePageSheets", u"IsOnlySelectedSheets",
                                       u"IsSuppressEmptyPages", u"View" })
    {
        CPPUNIT_ASSERT_MESSAGE(OUStringToOString(OUString(aName), RTL_TEXTENCODING_UTF8).getStr(),
                               !xDocument->hasOption(aName));
    }
    // The options every export sets are still there.
    CPPUNIT_ASSERT(xDocument->hasOption(u"RenderDevice"));
    bool bPerPageSize = false;
    CPPUNIT_ASSERT(xDocument->optionOf(u"PerPageSize", bPerPageSize));
    CPPUNIT_ASSERT(bPerPageSize);
}

void ExportFilterTest::testCalcPrintOptionsAreForwarded()
{
    // A caller can hand the print options of the Calc print dialog over as
    // FilterData.  The values reach the render options with the names and the
    // types Calc reads (ScModelObj::FillRenderMarkData() and
    // getRendererCount()), so the export paginates like the print dialog.
    utl::TempFileNamed aTarget;
    aTarget.EnableKillingFile();

    rtl::Reference<MockRenderable> xDocument(new MockRenderable(2, -1, -1));
    rtl::Reference<filter::ofd::ExportFilter> xFilter(new filter::ofd::ExportFilter(m_xContext));
    xFilter->setSourceDocument(uno::Reference<lang::XComponent>(xDocument.get()));

    rtl::Reference<MockController> xController(new MockController);
    std::vector<beans::PropertyValue> aFilterData{
        comphelper::makePropertyValue(u"PrintContent"_ustr, sal_Int32(2)),
        comphelper::makePropertyValue(u"PrintRange"_ustr, sal_Int32(1)),
        comphelper::makePropertyValue(u"PageRange"_ustr, u"2-3"_ustr),
        comphelper::makePropertyValue(u"EvenOdd"_ustr, sal_Int32(1)),
        comphelper::makePropertyValue(u"SinglePageSheets"_ustr, true),
        comphelper::makePropertyValue(u"IsOnlySelectedSheets"_ustr, true),
        comphelper::makePropertyValue(u"IsSuppressEmptyPages"_ustr, false),
        comphelper::makePropertyValue(
            u"View"_ustr, uno::Reference<frame::XController>(xController.get())),
    };
    std::vector<beans::PropertyValue> aDescriptor{
        comphelper::makePropertyValue(u"FileName"_ustr, aTarget.GetURL()),
        comphelper::makePropertyValue(u"FilterData"_ustr,
                                      comphelper::containerToSequence(aFilterData)),
    };
    CPPUNIT_ASSERT(xFilter->filter(comphelper::containerToSequence(aDescriptor)));

    sal_Int32 nValue = 0;
    CPPUNIT_ASSERT(xDocument->optionOf(u"PrintContent", nValue));
    CPPUNIT_ASSERT_EQUAL(sal_Int32(2), nValue);
    CPPUNIT_ASSERT(xDocument->optionOf(u"PrintRange", nValue));
    CPPUNIT_ASSERT_EQUAL(sal_Int32(1), nValue);
    CPPUNIT_ASSERT(xDocument->optionOf(u"EvenOdd", nValue));
    CPPUNIT_ASSERT_EQUAL(sal_Int32(1), nValue);
    OUString aPageRange;
    CPPUNIT_ASSERT(xDocument->optionOf(u"PageRange", aPageRange));
    CPPUNIT_ASSERT_EQUAL(u"2-3"_ustr, aPageRange);
    bool bValue = false;
    CPPUNIT_ASSERT(xDocument->optionOf(u"SinglePageSheets", bValue));
    CPPUNIT_ASSERT(bValue);
    CPPUNIT_ASSERT(xDocument->optionOf(u"IsOnlySelectedSheets", bValue));
    CPPUNIT_ASSERT(bValue);
    CPPUNIT_ASSERT(xDocument->optionOf(u"IsSuppressEmptyPages", bValue));
    CPPUNIT_ASSERT(!bValue);
    uno::Reference<frame::XController> xView;
    CPPUNIT_ASSERT(xDocument->optionOf(u"View", xView));
    CPPUNIT_ASSERT(xView == uno::Reference<frame::XController>(xController.get()));
}

void ExportFilterTest::testPrintOptionOfAWrongTypeIsIgnored()
{
    // The options are forwarded with the type the module expects.  A value of
    // another type (a string page range as a number, for example) is dropped
    // instead of being passed on, so the pagination keeps the default.  The
    // "pages" choice of the print dialog follows the type check as well: a page
    // range Calc cannot read must not switch that choice on.
    utl::TempFileNamed aTarget;
    aTarget.EnableKillingFile();

    rtl::Reference<MockRenderable> xDocument(new MockRenderable(2, -1, -1));
    rtl::Reference<filter::ofd::ExportFilter> xFilter(new filter::ofd::ExportFilter(m_xContext));
    xFilter->setSourceDocument(uno::Reference<lang::XComponent>(xDocument.get()));

    std::vector<beans::PropertyValue> aFilterData{
        comphelper::makePropertyValue(u"EvenOdd"_ustr, u"1"_ustr),
        comphelper::makePropertyValue(u"PageRange"_ustr, sal_Int32(2)),
        comphelper::makePropertyValue(u"View"_ustr, u"not a controller"_ustr),
    };
    std::vector<beans::PropertyValue> aDescriptor{
        comphelper::makePropertyValue(u"FileName"_ustr, aTarget.GetURL()),
        comphelper::makePropertyValue(u"FilterData"_ustr,
                                      comphelper::containerToSequence(aFilterData)),
    };
    CPPUNIT_ASSERT(xFilter->filter(comphelper::containerToSequence(aDescriptor)));
    CPPUNIT_ASSERT(!xDocument->hasOption(u"EvenOdd"));
    CPPUNIT_ASSERT(!xDocument->hasOption(u"PageRange"));
    CPPUNIT_ASSERT(!xDocument->hasOption(u"PrintRange"));
    CPPUNIT_ASSERT(!xDocument->hasOption(u"View"));
    CPPUNIT_ASSERT_EQUAL(size_t(2), xDocument->maRenderedPages.size());
}

void ExportFilterTest::testPageRangeEnablesThePageChoice()
{
    // Calc reads the "Pages" field only while the "print the pages" choice is
    // active (PrintRange = 1), the radio button of the print dialog.  A caller
    // that names pages means them, so the exporter sets the choice when the
    // caller did not, and keeps the caller's value when it did.  Only a page
    // range that passes the type check of the filter names pages.
    utl::TempFileNamed aTarget;
    aTarget.EnableKillingFile();
    rtl::Reference<MockRenderable> xDocument(new MockRenderable(2, -1, -1));
    rtl::Reference<filter::ofd::ExportFilter> xFilter(new filter::ofd::ExportFilter(m_xContext));
    xFilter->setSourceDocument(uno::Reference<lang::XComponent>(xDocument.get()));

    auto exportWith = [&](std::vector<beans::PropertyValue>&& rFilterData) {
        std::vector<beans::PropertyValue> aDescriptor{
            comphelper::makePropertyValue(u"FileName"_ustr, aTarget.GetURL()),
            comphelper::makePropertyValue(u"FilterData"_ustr,
                                          comphelper::containerToSequence(rFilterData)),
        };
        CPPUNIT_ASSERT(xFilter->filter(comphelper::containerToSequence(aDescriptor)));
    };

    exportWith({ comphelper::makePropertyValue(u"PageRange"_ustr, u"2-3"_ustr) });
    sal_Int32 nPrintRange = -1;
    CPPUNIT_ASSERT(xDocument->optionOf(u"PrintRange", nPrintRange));
    CPPUNIT_ASSERT_EQUAL(sal_Int32(1), nPrintRange);
    OUString aPageRange;
    CPPUNIT_ASSERT(xDocument->optionOf(u"PageRange", aPageRange));
    CPPUNIT_ASSERT_EQUAL(u"2-3"_ustr, aPageRange);

    exportWith({ comphelper::makePropertyValue(u"PageRange"_ustr, u"2-3"_ustr),
                 comphelper::makePropertyValue(u"PrintRange"_ustr, sal_Int32(0)) });
    CPPUNIT_ASSERT(xDocument->optionOf(u"PrintRange", nPrintRange));
    CPPUNIT_ASSERT_EQUAL(sal_Int32(0), nPrintRange);

    // A page range of the wrong type is dropped (Calc reads a string), and the
    // choice is not switched on for a value the module never sees.
    exportWith({ comphelper::makePropertyValue(u"PageRange"_ustr, sal_Int32(2)) });
    CPPUNIT_ASSERT(!xDocument->hasOption(u"PageRange"));
    CPPUNIT_ASSERT(!xDocument->hasOption(u"PrintRange"));

    // A "print the pages" value Calc cannot read is dropped as well; the page
    // range the caller did supply stays meaningful, so the choice is added.
    exportWith({ comphelper::makePropertyValue(u"PageRange"_ustr, u"2-3"_ustr),
                 comphelper::makePropertyValue(u"PrintRange"_ustr, u"1"_ustr) });
    CPPUNIT_ASSERT(xDocument->optionOf(u"PrintRange", nPrintRange));
    CPPUNIT_ASSERT_EQUAL(sal_Int32(1), nPrintRange);
    CPPUNIT_ASSERT(xDocument->optionOf(u"PageRange", aPageRange));
    CPPUNIT_ASSERT_EQUAL(u"2-3"_ustr, aPageRange);

    // Without a page range the choice is not added at all.
    exportWith({});
    CPPUNIT_ASSERT(!xDocument->hasOption(u"PrintRange"));
}

void ExportFilterTest::testTextDocumentPageRangeSelectsThePages()
{
    // A text document paginates every page of the document for the PDF export,
    // which then walks the page range itself and asks for the pages inside it.  The
    // OFD export therefore has to select the pages of the range too, otherwise the
    // option changes the navigation data of the module but not the pages of the
    // package.  The pages keep the paper they report, and the first and the last
    // page of the output are marked by their position in the range.
    utl::TempFileNamed aTarget;
    aTarget.EnableKillingFile();

    rtl::Reference<MockRenderable> xDocument(new MockRenderable(3, -1, -1));
    xDocument->maServices = { u"com.sun.star.text.TextDocument"_ustr };
    xDocument->maPageSizes = { awt::Size(21000, 29700),   // A4 portrait
                               awt::Size(29700, 21000),   // A4 landscape
                               awt::Size(14800, 21000) }; // A5 portrait
    rtl::Reference<filter::ofd::ExportFilter> xFilter(new filter::ofd::ExportFilter(m_xContext));
    xFilter->setSourceDocument(uno::Reference<lang::XComponent>(xDocument.get()));

    auto exportWith = [&](const OUString& rPageRange) {
        std::vector<beans::PropertyValue> aDescriptor{
            comphelper::makePropertyValue(u"FileName"_ustr, aTarget.GetURL()),
            comphelper::makePropertyValue(u"FilterData"_ustr,
                                          comphelper::containerToSequence(
                                              std::vector<beans::PropertyValue>{
                                                  comphelper::makePropertyValue(u"PageRange"_ustr,
                                                                                rPageRange),
                                              })),
        };
        CPPUNIT_ASSERT(xFilter->filter(comphelper::containerToSequence(aDescriptor)));
    };

    // One page: only the second page of the document is rendered and written.
    exportWith(u"2"_ustr);
    CPPUNIT_ASSERT_EQUAL(size_t(1), xDocument->maRenderedPages.size());
    CPPUNIT_ASSERT_EQUAL(sal_Int32(1), xDocument->maRenderedPages[0]);
    CPPUNIT_ASSERT_EQUAL(size_t(1), xDocument->maPageBoundary.size());
    CPPUNIT_ASSERT(xDocument->maPageBoundary[0].first);
    CPPUNIT_ASSERT(xDocument->maPageBoundary[0].second);
    // Empty pages stay part of the output (the exporter never skips them), so a
    // page range never renumbers the pages that follow a blank one.
    CPPUNIT_ASSERT(!xDocument->mbSkipEmptyPages);

    std::string aZip;
    CPPUNIT_ASSERT(ofdtest::readAll(aTarget.GetURL(), aZip));
    std::string aContent;
    CPPUNIT_ASSERT(ofdtest::readEntry(aZip, "Doc_0/Pages/Page_0/Content.xml", aContent));
    CPPUNIT_ASSERT_EQUAL(std::string("0 0 297 210"),
                         ofdtest::elementText(aContent, "PhysicalBox"));
    CPPUNIT_ASSERT(!ofdtest::readEntry(aZip, "Doc_0/Pages/Page_1/Content.xml", aContent));

    // A page range of separate pages writes the pages the range names, and the
    // first and the last page of the output are the ends of that set.
    xDocument->maRenderedPages.clear();
    xDocument->maPageBoundary.clear();
    exportWith(u"1,3"_ustr);
    CPPUNIT_ASSERT_EQUAL(size_t(2), xDocument->maRenderedPages.size());
    CPPUNIT_ASSERT_EQUAL(sal_Int32(0), xDocument->maRenderedPages[0]);
    CPPUNIT_ASSERT_EQUAL(sal_Int32(2), xDocument->maRenderedPages[1]);
    CPPUNIT_ASSERT(xDocument->maPageBoundary[0].first);
    CPPUNIT_ASSERT(!xDocument->maPageBoundary[0].second);
    CPPUNIT_ASSERT(!xDocument->maPageBoundary[1].first);
    CPPUNIT_ASSERT(xDocument->maPageBoundary[1].second);

    CPPUNIT_ASSERT(ofdtest::readAll(aTarget.GetURL(), aZip));
    CPPUNIT_ASSERT(ofdtest::readEntry(aZip, "Doc_0/Pages/Page_0/Content.xml", aContent));
    CPPUNIT_ASSERT_EQUAL(std::string("0 0 210 297"),
                         ofdtest::elementText(aContent, "PhysicalBox"));
    CPPUNIT_ASSERT(ofdtest::readEntry(aZip, "Doc_0/Pages/Page_1/Content.xml", aContent));
    CPPUNIT_ASSERT_EQUAL(std::string("0 0 148 210"),
                         ofdtest::elementText(aContent, "PhysicalBox"));
    CPPUNIT_ASSERT(!ofdtest::readEntry(aZip, "Doc_0/Pages/Page_2/Content.xml", aContent));

    // A page without content is a page of the package as well, and the range
    // keeps both pages in order.
    xDocument->maEmptyPages = { 1 };
    xDocument->maRenderedPages.clear();
    xDocument->maPageBoundary.clear();
    exportWith(u"1-2"_ustr);
    CPPUNIT_ASSERT_EQUAL(size_t(2), xDocument->maRenderedPages.size());
    CPPUNIT_ASSERT_EQUAL(sal_Int32(0), xDocument->maRenderedPages[0]);
    CPPUNIT_ASSERT_EQUAL(sal_Int32(1), xDocument->maRenderedPages[1]);
    CPPUNIT_ASSERT(ofdtest::readAll(aTarget.GetURL(), aZip));
    CPPUNIT_ASSERT(ofdtest::readEntry(aZip, "Doc_0/Pages/Page_0/Content.xml", aContent));
    CPPUNIT_ASSERT(ofdtest::readEntry(aZip, "Doc_0/Pages/Page_1/Content.xml", aContent));
    CPPUNIT_ASSERT_EQUAL(std::string("0 0 297 210"),
                         ofdtest::elementText(aContent, "PhysicalBox"));
    CPPUNIT_ASSERT(!ofdtest::readEntry(aZip, "Doc_0/Pages/Page_2/Content.xml", aContent));
}

void ExportFilterTest::testTextDocumentPageRangeKeepsTheNavigationOnItsPage()
{
    // The page numbers a text document records are the positions of the pages in
    // the page set of the output (SwEnhancedPDFExportHelper numbers them with the
    // PageRange enumeration), not renderer indices.  Treating them as renderer
    // indices dropped the heading and the link of the only exported page of a
    // PageRange=2 export, because that renderer produced no page of its own.
    utl::TempFileNamed aTarget;
    aTarget.EnableKillingFile();

    rtl::Reference<MockRenderable> xDocument(new MockRenderable(2, -1, -1));
    xDocument->maServices = { u"com.sun.star.text.TextDocument"_ustr };
    xDocument->mbRecordNavigation = true;
    rtl::Reference<filter::ofd::ExportFilter> xFilter(new filter::ofd::ExportFilter(m_xContext));
    xFilter->setSourceDocument(uno::Reference<lang::XComponent>(xDocument.get()));

    std::vector<beans::PropertyValue> aDescriptor{
        comphelper::makePropertyValue(u"FileName"_ustr, aTarget.GetURL()),
        comphelper::makePropertyValue(u"FilterData"_ustr,
                                      comphelper::containerToSequence(
                                          std::vector<beans::PropertyValue>{
                                              comphelper::makePropertyValue(u"PageRange"_ustr,
                                                                            u"2"_ustr),
                                          })),
    };
    CPPUNIT_ASSERT(xFilter->filter(comphelper::containerToSequence(aDescriptor)));

    // The renderer drew the second page of the document, and numbered what it
    // recorded as page 0 of the two page export.
    CPPUNIT_ASSERT_EQUAL(size_t(1), xDocument->maRenderedPages.size());
    CPPUNIT_ASSERT_EQUAL(sal_Int32(1), xDocument->maRenderedPages[0]);
    CPPUNIT_ASSERT_EQUAL(size_t(1), xDocument->maRecordedNavigationPages.size());
    CPPUNIT_ASSERT_EQUAL(sal_Int32(0), xDocument->maRecordedNavigationPages[0]);

    std::string aZip;
    CPPUNIT_ASSERT(ofdtest::readAll(aTarget.GetURL(), aZip));
    std::string aDocumentXml;
    CPPUNIT_ASSERT(ofdtest::readEntry(aZip, "Doc_0/Document.xml", aDocumentXml));
    const std::string aPageId = pageIdOf(aDocumentXml, "Pages/Page_0/Content.xml");
    CPPUNIT_ASSERT(!aPageId.empty());
    // The heading of the second page points at the only page of the package.
    CPPUNIT_ASSERT(aDocumentXml.find("<ofd:OutlineElem Title=\"Heading 1\">")
                   != std::string::npos);
    CPPUNIT_ASSERT(aDocumentXml.find("<ofd:Dest PageID=\"" + aPageId + "\"/>")
                   != std::string::npos);
    // The link of the second page is an annotation of that page as well, with the
    // coordinates of the page the module drew.
    std::string aAnnotationIndex;
    CPPUNIT_ASSERT(
        ofdtest::readEntry(aZip, "Doc_0/Annotations/Annotations.xml", aAnnotationIndex));
    CPPUNIT_ASSERT(aAnnotationIndex.find("PageID=\"" + aPageId + "\"") != std::string::npos);
    std::string aPageAnnotations;
    CPPUNIT_ASSERT(ofdtest::readEntry(aZip, "Doc_0/Annotations/Page_0.xml", aPageAnnotations));
    CPPUNIT_ASSERT(aPageAnnotations.find("https://example.org/page1") != std::string::npos);
    // A link the drawinglayer recorded without a page number is on the page the
    // device was drawing as well.
    CPPUNIT_ASSERT(aPageAnnotations.find("https://example.org/current1") != std::string::npos);
    CPPUNIT_ASSERT(aPageAnnotations.find("Boundary=\"10 10 40 10\"") != std::string::npos);
    CPPUNIT_ASSERT(
        !ofdtest::readEntry(aZip, "Doc_0/Annotations/Page_1.xml", aPageAnnotations));
}

void ExportFilterTest::testPageRangeIsLeftToTheModuleThatAppliesIt()
{
    // A spreadsheet reads the print options while it paginates, so its renderer
    // count is already the page set the caller asked for.  Selecting the pages a
    // second time would drop pages the module returned, so the range stays with
    // the module.
    utl::TempFileNamed aTarget;
    aTarget.EnableKillingFile();

    rtl::Reference<MockRenderable> xDocument(new MockRenderable(3, -1, -1));
    xDocument->maServices = { u"com.sun.star.sheet.SpreadsheetDocument"_ustr };
    rtl::Reference<filter::ofd::ExportFilter> xFilter(new filter::ofd::ExportFilter(m_xContext));
    xFilter->setSourceDocument(uno::Reference<lang::XComponent>(xDocument.get()));

    std::vector<beans::PropertyValue> aDescriptor{
        comphelper::makePropertyValue(u"FileName"_ustr, aTarget.GetURL()),
        comphelper::makePropertyValue(u"FilterData"_ustr,
                                      comphelper::containerToSequence(
                                          std::vector<beans::PropertyValue>{
                                              comphelper::makePropertyValue(u"PageRange"_ustr,
                                                                            u"1,3"_ustr),
                                          })),
    };
    CPPUNIT_ASSERT(xFilter->filter(comphelper::containerToSequence(aDescriptor)));

    CPPUNIT_ASSERT_EQUAL(size_t(3), xDocument->maRenderedPages.size());
    CPPUNIT_ASSERT_EQUAL(sal_Int32(0), xDocument->maRenderedPages[0]);
    CPPUNIT_ASSERT_EQUAL(sal_Int32(1), xDocument->maRenderedPages[1]);
    CPPUNIT_ASSERT_EQUAL(sal_Int32(2), xDocument->maRenderedPages[2]);
    // The option still reaches the module, which is the one that applies it.
    OUString aPageRange;
    CPPUNIT_ASSERT(xDocument->optionOf(u"PageRange", aPageRange));
    CPPUNIT_ASSERT_EQUAL(u"1,3"_ustr, aPageRange);
}

void ExportFilterTest::testPageRangeWithoutPagesCreatesNoTarget()
{
    // A page range outside the document selects no page; an OFD without pages
    // would be rejected by readers, so nothing is written.
    utl::TempFileNamed aTarget;
    aTarget.EnableKillingFile();
    const OUString aURL = aTarget.GetURL();
    CPPUNIT_ASSERT_EQUAL(osl::File::E_None, osl::File::remove(aURL));

    rtl::Reference<MockRenderable> xDocument(new MockRenderable(2, -1, -1));
    xDocument->maServices = { u"com.sun.star.text.TextDocument"_ustr };
    rtl::Reference<filter::ofd::ExportFilter> xFilter(new filter::ofd::ExportFilter(m_xContext));
    xFilter->setSourceDocument(uno::Reference<lang::XComponent>(xDocument.get()));

    std::vector<beans::PropertyValue> aDescriptor{
        comphelper::makePropertyValue(u"FileName"_ustr, aURL),
        comphelper::makePropertyValue(u"FilterData"_ustr,
                                      comphelper::containerToSequence(
                                          std::vector<beans::PropertyValue>{
                                              comphelper::makePropertyValue(u"PageRange"_ustr,
                                                                            u"7"_ustr),
                                          })),
    };
    CPPUNIT_ASSERT(!xFilter->filter(comphelper::containerToSequence(aDescriptor)));
    CPPUNIT_ASSERT_EQUAL(u"page-count"_ustr, xFilter->getFailureStage());
    CPPUNIT_ASSERT(!xFilter->getFailureMessage().isEmpty());
    CPPUNIT_ASSERT(xDocument->maRenderedPages.empty());
    CPPUNIT_ASSERT(readFileBytes(aURL).empty());
}


void ExportFilterTest::testNotesPagesAreAppended()
{
    // A presentation can export its presenter notes as a second page set: the
    // PDF export offers that with "ExportNotesPages" and appends the notes pages
    // after the slides.  The OFD export has to write the same pages in the same
    // order, each with the paper of the page it draws.
    utl::TempFileNamed aTarget;
    aTarget.EnableKillingFile();

    rtl::Reference<MockRenderable> xDocument(new MockRenderable(2, -1, -1));
    xDocument->maServices = { u"com.sun.star.presentation.PresentationDocument"_ustr };
    xDocument->mnNotesPages = 2;
    xDocument->maPageSizes = { awt::Size(28000, 15750), awt::Size(28000, 15750) };
    xDocument->maNotesPageSizes = { awt::Size(21590, 27940) };
    rtl::Reference<filter::ofd::ExportFilter> xFilter(new filter::ofd::ExportFilter(m_xContext));
    xFilter->setSourceDocument(uno::Reference<lang::XComponent>(xDocument.get()));

    std::vector<beans::PropertyValue> aFilterData{
        comphelper::makePropertyValue(u"ExportNotesPages"_ustr, true),
    };
    std::vector<beans::PropertyValue> aDescriptor{
        comphelper::makePropertyValue(u"FileName"_ustr, aTarget.GetURL()),
        comphelper::makePropertyValue(u"FilterData"_ustr,
                                      comphelper::containerToSequence(aFilterData)),
    };
    CPPUNIT_ASSERT(xFilter->filter(comphelper::containerToSequence(aDescriptor)));

    // The slides first, then one notes page per slide.
    CPPUNIT_ASSERT(xDocument->maRenderedPages == std::vector<sal_Int32>({ 0, 1, 0, 1 }));
    CPPUNIT_ASSERT(xDocument->maRenderedNotes == std::vector<bool>({ false, false, true, true }));

    std::string aZip;
    CPPUNIT_ASSERT(ofdtest::readAll(aTarget.GetURL(), aZip));
    static const std::vector<std::string> aExpected{ "0 0 280 157.5", "0 0 280 157.5",
                                                     "0 0 215.9 279.4", "0 0 215.9 279.4" };
    for (size_t i = 0; i < aExpected.size(); ++i)
    {
        std::string aContent;
        CPPUNIT_ASSERT_MESSAGE(std::to_string(i + 1),
                               ofdtest::readEntry(aZip,
                                                  "Doc_0/Pages/Page_" + std::to_string(i)
                                                      + "/Content.xml",
                                                  aContent));
        CPPUNIT_ASSERT_EQUAL(aExpected[i], ofdtest::elementText(aContent, "PhysicalBox"));
    }
}

void ExportFilterTest::testNotesOnlyPages()
{
    // "ExportOnlyNotesPages" leaves the slides out and exports the notes pages
    // of every slide, again the behaviour of the PDF export.  A notes only
    // export has no slide page to address, so it writes no outline and no link.
    utl::TempFileNamed aTarget;
    aTarget.EnableKillingFile();

    rtl::Reference<MockRenderable> xDocument(new MockRenderable(2, -1, -1));
    xDocument->maServices = { u"com.sun.star.presentation.PresentationDocument"_ustr };
    xDocument->mnNotesPages = 2;
    rtl::Reference<filter::ofd::ExportFilter> xFilter(new filter::ofd::ExportFilter(m_xContext));
    xFilter->setSourceDocument(uno::Reference<lang::XComponent>(xDocument.get()));

    std::vector<beans::PropertyValue> aFilterData{
        comphelper::makePropertyValue(u"ExportNotesPages"_ustr, true),
        comphelper::makePropertyValue(u"ExportOnlyNotesPages"_ustr, true),
    };
    std::vector<beans::PropertyValue> aDescriptor{
        comphelper::makePropertyValue(u"FileName"_ustr, aTarget.GetURL()),
        comphelper::makePropertyValue(u"FilterData"_ustr,
                                      comphelper::containerToSequence(aFilterData)),
    };
    CPPUNIT_ASSERT(xFilter->filter(comphelper::containerToSequence(aDescriptor)));

    CPPUNIT_ASSERT(xDocument->maRenderedPages == std::vector<sal_Int32>({ 0, 1 }));
    CPPUNIT_ASSERT(xDocument->maRenderedNotes == std::vector<bool>({ true, true }));

    std::string aZip;
    CPPUNIT_ASSERT(ofdtest::readAll(aTarget.GetURL(), aZip));
    std::string aContent;
    CPPUNIT_ASSERT(ofdtest::readEntry(aZip, "Doc_0/Pages/Page_0/Content.xml", aContent));
    CPPUNIT_ASSERT_EQUAL(std::string("0 0 215.9 279.4"),
                         ofdtest::elementText(aContent, "PhysicalBox"));
    CPPUNIT_ASSERT(!ofdtest::readEntry(aZip, "Doc_0/Pages/Page_2/Content.xml", aContent));
}

void ExportFilterTest::testNotesPagesOfHiddenSlidesAreSkipped()
{
    // A hidden slide is not part of the export, and neither is its notes page:
    // the notes pass skips the page the export skipped, without shifting the
    // notes pages of the remaining slides.
    utl::TempFileNamed aTarget;
    aTarget.EnableKillingFile();

    rtl::Reference<MockRenderable> xDocument(new MockRenderable(3, -1, -1));
    xDocument->maServices = { u"com.sun.star.presentation.PresentationDocument"_ustr };
    xDocument->maExcludedPages = { 1 };
    xDocument->mnNotesPages = 3;
    rtl::Reference<filter::ofd::ExportFilter> xFilter(new filter::ofd::ExportFilter(m_xContext));
    xFilter->setSourceDocument(uno::Reference<lang::XComponent>(xDocument.get()));

    std::vector<beans::PropertyValue> aFilterData{
        comphelper::makePropertyValue(u"ExportNotesPages"_ustr, true),
    };
    std::vector<beans::PropertyValue> aDescriptor{
        comphelper::makePropertyValue(u"FileName"_ustr, aTarget.GetURL()),
        comphelper::makePropertyValue(u"FilterData"_ustr,
                                      comphelper::containerToSequence(aFilterData)),
    };
    CPPUNIT_ASSERT(xFilter->filter(comphelper::containerToSequence(aDescriptor)));

    // The hidden slide is not even rendered, in either pass.
    CPPUNIT_ASSERT(xDocument->maRenderedPages == std::vector<sal_Int32>({ 0, 2, 0, 2 }));
    CPPUNIT_ASSERT(xDocument->maRenderedNotes == std::vector<bool>({ false, false, true, true }));

    std::string aZip;
    CPPUNIT_ASSERT(ofdtest::readAll(aTarget.GetURL(), aZip));
    std::string aContent;
    CPPUNIT_ASSERT(ofdtest::readEntry(aZip, "Doc_0/Pages/Page_3/Content.xml", aContent));
    CPPUNIT_ASSERT(!ofdtest::readEntry(aZip, "Doc_0/Pages/Page_4/Content.xml", aContent));
}

void ExportFilterTest::testNotesPagesNeedAPresentation()
{
    // Only a presentation paginates notes pages.  A document of another module
    // ignores the option, so it must not be asked for a second pass of the pages
    // it already rendered: the export keeps the single pass it had before.
    utl::TempFileNamed aTarget;
    aTarget.EnableKillingFile();

    rtl::Reference<MockRenderable> xDocument(new MockRenderable(2, -1, -1));
    xDocument->maServices = { u"com.sun.star.spreadsheet.SpreadsheetDocument"_ustr };
    rtl::Reference<filter::ofd::ExportFilter> xFilter(new filter::ofd::ExportFilter(m_xContext));
    xFilter->setSourceDocument(uno::Reference<lang::XComponent>(xDocument.get()));

    std::vector<beans::PropertyValue> aFilterData{
        comphelper::makePropertyValue(u"ExportNotesPages"_ustr, true),
    };
    std::vector<beans::PropertyValue> aDescriptor{
        comphelper::makePropertyValue(u"FileName"_ustr, aTarget.GetURL()),
        comphelper::makePropertyValue(u"FilterData"_ustr,
                                      comphelper::containerToSequence(aFilterData)),
    };
    CPPUNIT_ASSERT(xFilter->filter(comphelper::containerToSequence(aDescriptor)));

    CPPUNIT_ASSERT(xDocument->maRenderedPages == std::vector<sal_Int32>({ 0, 1 }));
    CPPUNIT_ASSERT(xDocument->maRenderedNotes == std::vector<bool>({ false, false }));
}

void ExportFilterTest::testCommandLineFilterOptionsAreRead()
{
    // The command line has no typed FilterData: it passes the options as one
    // JSON text named "FilterOptions", which the PDF filter decodes.  The OFD
    // export reads it the same way, and a typed FilterData always wins.
    utl::TempFileNamed aTarget;
    aTarget.EnableKillingFile();

    rtl::Reference<MockRenderable> xDocument(new MockRenderable(1, -1, -1));
    xDocument->maServices = { u"com.sun.star.presentation.PresentationDocument"_ustr };
    xDocument->mnNotesPages = 1;
    rtl::Reference<filter::ofd::ExportFilter> xFilter(new filter::ofd::ExportFilter(m_xContext));
    xFilter->setSourceDocument(uno::Reference<lang::XComponent>(xDocument.get()));

    std::vector<beans::PropertyValue> aDescriptor{
        comphelper::makePropertyValue(u"FileName"_ustr, aTarget.GetURL()),
        comphelper::makePropertyValue(
            u"FilterOptions"_ustr,
            u"{\"ExportNotesPages\":{\"type\":\"boolean\",\"value\":\"true\"}}"_ustr),
    };
    CPPUNIT_ASSERT(xFilter->filter(comphelper::containerToSequence(aDescriptor)));
    CPPUNIT_ASSERT(xDocument->maRenderedNotes == std::vector<bool>({ false, true }));

    // A FilterData of the caller is not mixed with the JSON text: the typed
    // values are the ones the caller means.
    xDocument->maRenderedNotes.clear();
    std::vector<beans::PropertyValue> aFilterData{
        comphelper::makePropertyValue(u"ExportNotesPages"_ustr, false),
    };
    std::vector<beans::PropertyValue> aTyped{
        comphelper::makePropertyValue(u"FileName"_ustr, aTarget.GetURL()),
        comphelper::makePropertyValue(
            u"FilterOptions"_ustr,
            u"{\"ExportNotesPages\":{\"type\":\"boolean\",\"value\":\"true\"}}"_ustr),
        comphelper::makePropertyValue(u"FilterData"_ustr,
                                      comphelper::containerToSequence(aFilterData)),
    };
    CPPUNIT_ASSERT(xFilter->filter(comphelper::containerToSequence(aTyped)));
    CPPUNIT_ASSERT(xDocument->maRenderedNotes == std::vector<bool>({ false }));
}

CPPUNIT_TEST_SUITE_REGISTRATION(ExportFilterTest);
}

/* vim:set shiftwidth=4 softtabstop=4 expandtab: */
