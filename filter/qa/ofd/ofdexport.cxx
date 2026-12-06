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

#include <com/sun/star/awt/Size.hpp>
#include <com/sun/star/awt/XDevice.hpp>
#include <com/sun/star/awt/XGraphics.hpp>
#include <com/sun/star/beans/PropertyValue.hpp>
#include <com/sun/star/document/XFilter.hpp>
#include <com/sun/star/io/XOutputStream.hpp>
#include <com/sun/star/lang/XComponent.hpp>
#include <com/sun/star/task/XStatusIndicator.hpp>
#include <com/sun/star/util/Color.hpp>
#include <com/sun/star/view/XRenderable.hpp>

#include <comphelper/propertyvalue.hxx>
#include <comphelper/sequence.hxx>
#include <cppuhelper/implbase.hxx>
#include <osl/file.hxx>
#include <rtl/ref.hxx>
#include <tools/stream.hxx>
#include <unotools/tempfile.hxx>

#include <test/bootstrapfixture.hxx>

#include <cppunit/extensions/HelperMacros.h>
#include <cppunit/plugin/TestPlugIn.h>

#include <functional>
#include <string>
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

/** A document that renders a fixed number of pages into the render device and
    can fail or cancel on a given page. */
class MockRenderable final
    : public cppu::WeakImplHelper<view::XRenderable, lang::XComponent>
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

    sal_Int32 SAL_CALL getRendererCount(const uno::Any&,
                                        const uno::Sequence<beans::PropertyValue>&) override
    {
        return mnPages;
    }

    uno::Sequence<beans::PropertyValue> SAL_CALL
    getRenderer(sal_Int32, const uno::Any&,
                const uno::Sequence<beans::PropertyValue>&) override
    {
        return { comphelper::makePropertyValue(u"PageSize"_ustr, awt::Size(21000, 29700)) };
    }

    void SAL_CALL render(sal_Int32 nIndex, const uno::Any&,
                         const uno::Sequence<beans::PropertyValue>& rOptions) override
    {
        ++mnRenderCalls;
        // Draw part of the page before anything can go wrong, so that a failed
        // page already holds recorded drawing operations.
        draw(rOptions, nIndex);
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

    sal_Int32 mnPages;
    sal_Int32 mnFailPage;
    sal_Int32 mnCancelPage;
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

    CPPUNIT_TEST_SUITE(ExportFilterTest);
    CPPUNIT_TEST(testRenderFailureKeepsExistingTarget);
    CPPUNIT_TEST(testRenderFailureCreatesNoTarget);
    CPPUNIT_TEST(testRenderFailureDeliversNothingToStream);
    CPPUNIT_TEST(testCancelDuringLastPage);
    CPPUNIT_TEST(testCancelAfterPackageBeforeDelivery);
    CPPUNIT_TEST(testRetryAfterCancel);
    CPPUNIT_TEST(testSuccessfulExportThroughStream);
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

CPPUNIT_TEST_SUITE_REGISTRATION(ExportFilterTest);
}

/* vim:set shiftwidth=4 softtabstop=4 expandtab: */
