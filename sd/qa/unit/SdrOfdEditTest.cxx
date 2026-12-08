/* -*- Mode: C++; tab-width: 4; indent-tabs-mode: nil; c-basic-offset: 4 -*- */
/*
 * This file is part of the LibreOffice project.
 *
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */

#include <test/unoapi_test.hxx>

#include <chrono>
#include <cstdlib>
#include <iostream>
#include <thread>

#include <comphelper/propertysequence.hxx>
#include <comphelper/propertyvalue.hxx>
#include <unotools/tempfile.hxx>

#include <svx/svdorect.hxx>
#include <svx/svdograf.hxx>
#include <svx/svdogrp.hxx>
#include <svx/svdopath.hxx>
#include <svx/sdgcpitm.hxx>
#include <svx/xfillit0.hxx>
#include <svx/svdview.hxx>
#include <svx/svdpagv.hxx>
#include <vcl/svapp.hxx>

#include <basegfx/polygon/b2dpolypolygon.hxx>
#include <basegfx/polygon/b2dpolypolygontools.hxx>

#include <DrawDocShell.hxx>
#include <OfdFastDocument.hxx>
#include <com/sun/star/awt/Size.hpp>
#include <com/sun/star/presentation/ClickAction.hpp>
#include <com/sun/star/view/XRenderable.hpp>
#include <drawdoc.hxx>
#include <sdpage.hxx>
#include <svl/undo.hxx>
#include <unomodel.hxx>

using namespace css;

namespace
{
void pump(unsigned milliseconds)
{
    const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(milliseconds);
    do
    {
        Application::Reschedule();
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    } while (std::chrono::steady_clock::now() < until);
}

// Returns the number of standard page objects of the page. A deferred OFD page
// holds nothing but the reader preview until it is converted.
size_t objectCount(const SdrPage& page) { return page.GetObjCount(); }

// Compares a page-space rectangle in 1/100 mm, which is the unit the OFD
// conversion and the Draw model share.
void assertRect(const tools::Rectangle& rect, tools::Long left, tools::Long top,
                tools::Long width, tools::Long height, double tolerance = 60)
{
    CPPUNIT_ASSERT_DOUBLES_EQUAL(double(left), double(rect.Left()), tolerance);
    CPPUNIT_ASSERT_DOUBLES_EQUAL(double(top), double(rect.Top()), tolerance);
    CPPUNIT_ASSERT_DOUBLES_EQUAL(double(width), double(rect.GetWidth()), tolerance);
    CPPUNIT_ASSERT_DOUBLES_EQUAL(double(height), double(rect.GetHeight()), tolerance);
}

bool isBitmapFill(const SdrObject& object)
{
    return object.GetMergedItem(XATTR_FILLSTYLE).GetValue() == css::drawing::FillStyle_BITMAP;
}
}

class SdrOfdEditTest : public UnoApiTest
{
public:
    SdrOfdEditTest()
        : UnoApiTest(u"/sd/qa/unit/data/"_ustr)
    {
    }

    SdDrawDocument& loadOfd(const OUString& name)
    {
        loadWithParams(createFileURL(name),
                       comphelper::InitPropertySequence({ { "FilterName", uno::Any(OUString::fromUtf8("draw_ofd_import")) },
                                                         { "ReadOnly", uno::Any(false) } }));
        auto* model = dynamic_cast<SdXImpressDocument*>(mxComponent.get());
        CPPUNIT_ASSERT(model);
        return *model->GetDocShell()->GetDoc();
    }

    // Waits until the deferred conversion of the page finishes.
    static void waitForReady(sd::OfdFastDocument& controller, const SdrView& view, SdrPage& page,
                             std::chrono::milliseconds timeout)
    {
        const auto deadline = std::chrono::steady_clock::now() + timeout;
        while (std::chrono::steady_clock::now() < deadline)
        {
            Application::Reschedule();
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
            if (controller.GetEditState(view) == sd::OfdFastDocument::EditState::Ready
                && objectCount(page) > 1)
                return;
        }
        CPPUNIT_FAIL("OFD page conversion did not finish");
    }
};

CPPUNIT_TEST_FIXTURE(SdrOfdEditTest, testDeferredPageConversionAndSave)
{
    SdDrawDocument& doc = loadOfd(u"ofd/deferred-edit.ofd"_ustr);
    auto* shell = doc.GetDocSh();
    CPPUNIT_ASSERT(shell);
    auto* controller = doc.GetOfdFastDocument();
    CPPUNIT_ASSERT(controller);

    const sal_uInt16 count = doc.GetSdPageCount(PageKind::Standard);
    CPPUNIT_ASSERT_EQUAL(sal_uInt16(4), count);
    // Opening the reader keeps one preview object per page; nothing is converted.
    for (sal_uInt16 index = 0; index < count; ++index)
        CPPUNIT_ASSERT_EQUAL(size_t(1), objectCount(*doc.GetSdPage(index, PageKind::Standard)));
    CPPUNIT_ASSERT_EQUAL(sal_uInt16(4), controller->GetPendingPageCount());

    auto* target = doc.GetSdPage(3, PageKind::Standard);
    rtl::Reference<SdrObject> preview = target->GetObj(0);
    SdrView view(doc);
    comphelper::ScopeGuard forget([&] { controller->ForgetView(view); });
    view.ShowSdrPage(target);

    // Reading mode is only UI read-only; the edit command clears it.
    shell->SetReadOnlyUI(true);
    controller->SetEditMode(false);
    controller->RequestCurrentPage(view);
    CPPUNIT_ASSERT_EQUAL(sd::OfdFastDocument::EditState::Ready, controller->GetEditState(view));
    CPPUNIT_ASSERT_EQUAL(size_t(1), objectCount(*target));

    shell->SetReadOnlyUI(false);
    controller->SetEditMode(true);
    const auto started = std::chrono::steady_clock::now();
    controller->RequestCurrentPage(view);
    // The request returns without waiting for the conversion.
    CPPUNIT_ASSERT_EQUAL(sd::OfdFastDocument::EditState::Preparing,
                         controller->GetEditState(view));
    waitForReady(*controller, view, *target, std::chrono::seconds(120));
    const auto readyMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                             std::chrono::steady_clock::now() - started)
                             .count();
    std::cerr << "ofd deferred page converted in " << readyMs << " ms" << std::endl;

    // The preview object is replaced by editable Draw objects.
    CPPUNIT_ASSERT(preview->getSdrPageFromSdrObject() != target);
    CPPUNIT_ASSERT(objectCount(*target) > 1);
    CPPUNIT_ASSERT_EQUAL(sal_uInt16(3), controller->GetPendingPageCount());
    // The conversion is not a user action: no undo step and no modification.
    if (auto* undo = doc.GetSdrUndoManager())
        CPPUNIT_ASSERT_EQUAL(size_t(0), undo->GetUndoActionCount());
    CPPUNIT_ASSERT(!shell->IsModified());

    // Print and PDF export keep using the reader page for pages that are not
    // converted yet: they must still hold exactly the preview object.
    CPPUNIT_ASSERT_EQUAL(size_t(1), objectCount(*doc.GetSdPage(0, PageKind::Standard)));

    // A user edit on the converted page survives page switches while the other
    // pages stay deferred. The object title is a plain Draw property that is
    // serialized into ODG, so it does not depend on object internals.
    SdrObject* edited = target->GetObj(0);
    edited->SetTitle(u"OFD edit marker"_ustr);
    shell->SetModified(true);
    auto* other = doc.GetSdPage(1, PageKind::Standard);
    view.ShowSdrPage(other);
    controller->RequestCurrentPage(view);
    pump(1500);
    view.ShowSdrPage(target);
    controller->RequestCurrentPage(view);
    pump(300);
    CPPUNIT_ASSERT_EQUAL(u"OFD edit marker"_ustr, edited->GetTitle());

    // Saving as ODG materializes every remaining page first.
    utl::TempFileNamed temp;
    temp.EnableKillingFile();
    const OUString url = temp.GetURL();
    uno::Reference<frame::XStorable> storable(mxComponent, uno::UNO_QUERY_THROW);
    storable->storeAsURL(url,
                         comphelper::InitPropertySequence({ { "FilterName", uno::Any(OUString::fromUtf8("draw8")) } }));
    CPPUNIT_ASSERT_EQUAL(sal_uInt16(0), controller->GetPendingPageCount());
    for (sal_uInt16 index = 0; index < count; ++index)
        CPPUNIT_ASSERT(objectCount(*doc.GetSdPage(index, PageKind::Standard)) > 1);
    // A successful save clears the modification flag of the user edit.
    CPPUNIT_ASSERT(!shell->IsModified());

    // The saved ODG reopens with all pages, without the OFD adapter.
    view.HideSdrPage();
    controller->ForgetView(view);
    // The document below is replaced, so the controller of the old document
    // must not be touched again.
    forget.dismiss();
    // The preview object belongs to the replaced document.
    preview.clear();
    loadFromURL(url);
    auto* reloaded = dynamic_cast<SdXImpressDocument*>(mxComponent.get());
    CPPUNIT_ASSERT(reloaded);
    SdDrawDocument& document = *reloaded->GetDocShell()->GetDoc();
    CPPUNIT_ASSERT(!document.GetOfdFastDocument());
    CPPUNIT_ASSERT_EQUAL(count, document.GetSdPageCount(PageKind::Standard));
    for (sal_uInt16 index = 0; index < count; ++index)
        CPPUNIT_ASSERT(objectCount(*document.GetSdPage(index, PageKind::Standard)) > 1);
    auto* reloadedTarget = document.GetSdPage(3, PageKind::Standard);
    bool found = false;
    for (size_t index = 0; index < reloadedTarget->GetObjCount(); ++index)
        if (reloadedTarget->GetObj(index)->GetTitle() == u"OFD edit marker"_ustr)
            found = true;
    CPPUNIT_ASSERT(found);
}

// The OFD export filter asks the model to materialize the pages that still show
// the reader preview before it paginates, so that a reading session can be
// exported without converting the pages page by page first.
CPPUNIT_TEST_FIXTURE(SdrOfdEditTest, testExportMaterializesDeferredPages)
{
    SdDrawDocument& doc = loadOfd(u"ofd/deferred-edit.ofd"_ustr);
    auto* shell = doc.GetDocSh();
    auto* controller = doc.GetOfdFastDocument();
    CPPUNIT_ASSERT(controller);
    const sal_uInt16 count = doc.GetSdPageCount(PageKind::Standard);
    CPPUNIT_ASSERT_EQUAL(count, controller->GetPendingPageCount());

    uno::Reference<view::XRenderable> xRenderable(mxComponent, uno::UNO_QUERY_THROW);
    uno::Any aSelection;
    aSelection <<= mxComponent;
    const uno::Sequence<beans::PropertyValue> aOptions{
        comphelper::makePropertyValue(u"MaterializeDeferredPages"_ustr, true),
        // Exporters write one sheet per page at the page's own size.
        comphelper::makePropertyValue(u"PerPageSize"_ustr, true)
    };
    CPPUNIT_ASSERT_EQUAL(sal_Int32(count), xRenderable->getRendererCount(aSelection, aOptions));
    CPPUNIT_ASSERT_EQUAL(sal_uInt16(0), controller->GetPendingPageCount());
    for (sal_uInt16 index = 0; index < count; ++index)
    {
        SdrPage* page = doc.GetSdPage(index, PageKind::Standard);
        CPPUNIT_ASSERT(objectCount(*page) > 1);
        // Every page reports its own paper size.
        awt::Size aSize;
        for (const auto& rValue : xRenderable->getRenderer(index, aSelection, aOptions))
            if (rValue.Name == "PageSize")
                rValue.Value >>= aSize;
        CPPUNIT_ASSERT_EQUAL(sal_Int32(page->GetSize().Width()), aSize.Width);
        CPPUNIT_ASSERT_EQUAL(sal_Int32(page->GetSize().Height()), aSize.Height);
    }
    // Without the request every page reports the print area of the document,
    // which is what the PDF export has always used as its page size.  Changing
    // that would change existing PDF output, so the per page size stays opt-in.
    const uno::Sequence<beans::PropertyValue> aDefaultOptions{
        comphelper::makePropertyValue(u"MaterializeDeferredPages"_ustr, true)
    };
    awt::Size aDocumentSize;
    for (sal_Int32 index = 0; index < count; ++index)
    {
        awt::Size aSize;
        for (const auto& rValue : xRenderable->getRenderer(index, aSelection, aDefaultOptions))
            if (rValue.Name == "PageSize")
                rValue.Value >>= aSize;
        if (index == 0)
            aDocumentSize = aSize;
        else
        {
            CPPUNIT_ASSERT_EQUAL(aDocumentSize.Width, aSize.Width);
            CPPUNIT_ASSERT_EQUAL(aDocumentSize.Height, aSize.Height);
        }
    }
    // Exporting does not count as saving the document.
    CPPUNIT_ASSERT(!shell->IsModified());
}

CPPUNIT_TEST_FIXTURE(SdrOfdEditTest, testRepeatedRequestMergesAndRetries)
{
    SdDrawDocument& doc = loadOfd(u"ofd/deferred-edit.ofd"_ustr);
    auto* shell = doc.GetDocSh();
    auto* controller = doc.GetOfdFastDocument();
    CPPUNIT_ASSERT(controller);
    shell->SetReadOnlyUI(false);
    controller->SetEditMode(true);

    auto* page = doc.GetSdPage(2, PageKind::Standard);
    SdrView view(doc);
    comphelper::ScopeGuard forget([&] { controller->ForgetView(view); });
    view.ShowSdrPage(page);
    // Repeated requests for the same page are merged instead of queued twice.
    for (int n = 0; n < 5; ++n)
        controller->RequestCurrentPage(view);
    CPPUNIT_ASSERT_EQUAL(sd::OfdFastDocument::EditState::Preparing,
                         controller->GetEditState(view));
    waitForReady(*controller, view, *page, std::chrono::seconds(120));
    const size_t converted = objectCount(*page);
    CPPUNIT_ASSERT(converted > 1);
    // A page that is already converted is not converted again.
    controller->RequestCurrentPage(view);
    CPPUNIT_ASSERT_EQUAL(sd::OfdFastDocument::EditState::Ready, controller->GetEditState(view));
    CPPUNIT_ASSERT_EQUAL(converted, objectCount(*page));
    // Leaving the edit mode drops pending work and unlocks the page again.
    controller->SetEditMode(false);
    CPPUNIT_ASSERT(!view.GetSdrPageView()->IsReadOnly());
}

CPPUNIT_TEST_FIXTURE(SdrOfdEditTest, testCloseDuringConversionKeepsDocumentUsable)
{
    SdDrawDocument& doc = loadOfd(u"ofd/deferred-edit.ofd"_ustr);
    auto* shell = doc.GetDocSh();
    auto* controller = doc.GetOfdFastDocument();
    CPPUNIT_ASSERT(controller);
    shell->SetReadOnlyUI(false);
    controller->SetEditMode(true);
    auto* page = doc.GetSdPage(1, PageKind::Standard);
    SdrView view(doc);
    view.ShowSdrPage(page);
    for (int n = 0; n < 4; ++n)
    {
        controller->RequestCurrentPage(view);
        pump(3);
    }
    // Destroying the view abandons the pending conversion without touching the
    // preview, and closing the document joins the parser thread. The page
    // pointer belongs to the closed document, so it is not used afterwards.
    controller->ForgetView(view);
    view.HideSdrPage();
    CPPUNIT_ASSERT_EQUAL(size_t(1), objectCount(*page));
    const sal_uInt16 pages = doc.GetSdPageCount(PageKind::Standard);
    pump(300);
    mxComponent->dispose();
    mxComponent.clear();
    CPPUNIT_ASSERT(!mxComponent.is());
    // The reader and the deferred editor still work after the close.
    SdDrawDocument& reopened = loadOfd(u"ofd/deferred-edit.ofd"_ustr);
    CPPUNIT_ASSERT_EQUAL(pages, reopened.GetSdPageCount(PageKind::Standard));
    CPPUNIT_ASSERT(reopened.GetOfdFastDocument());
    for (sal_uInt16 index = 0; index < pages; ++index)
        CPPUNIT_ASSERT_EQUAL(size_t(1),
                             objectCount(*reopened.GetSdPage(index, PageKind::Standard)));
}

CPPUNIT_TEST_FIXTURE(SdrOfdEditTest, testFailedConversionRollsBackAndRetries)
{
    SdDrawDocument& doc = loadOfd(u"ofd/deferred-edit.ofd"_ustr);
    auto* shell = doc.GetDocSh();
    auto* controller = doc.GetOfdFastDocument();
    CPPUNIT_ASSERT(controller);
    shell->SetReadOnlyUI(false);
    controller->SetEditMode(true);
    auto* page = doc.GetSdPage(2, PageKind::Standard);
    rtl::Reference<SdrObject> preview = page->GetObj(0);
    const auto propertiesBefore = controller->GetPendingPageCount();
    SdrView view(doc);
    comphelper::ScopeGuard forget([&] { controller->ForgetView(view); });
    view.ShowSdrPage(page);

    // The injected fault happens after the objects were swapped in, so the
    // rollback has to restore the preview, the page format and the properties.
    controller->FailNextConversionForTest(2);
    controller->RequestCurrentPage(view);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(120);
    while (controller->GetEditState(view) != sd::OfdFastDocument::EditState::Failed
           && std::chrono::steady_clock::now() < deadline)
    {
        Application::Reschedule();
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    CPPUNIT_ASSERT_EQUAL(sd::OfdFastDocument::EditState::Failed,
                         controller->GetEditState(view));
    // The reader preview is back and nothing else was left behind.
    CPPUNIT_ASSERT_EQUAL(size_t(1), objectCount(*page));
    CPPUNIT_ASSERT_EQUAL(preview.get(), page->GetObj(0));
    CPPUNIT_ASSERT_EQUAL(propertiesBefore, controller->GetPendingPageCount());

    // The same page request is the retry entry point.
    controller->RequestCurrentPage(view);
    CPPUNIT_ASSERT_EQUAL(sd::OfdFastDocument::EditState::Preparing,
                         controller->GetEditState(view));
    waitForReady(*controller, view, *page, std::chrono::seconds(120));
    CPPUNIT_ASSERT(objectCount(*page) > 1);
    CPPUNIT_ASSERT_EQUAL(sal_uInt16(propertiesBefore - 1), controller->GetPendingPageCount());
}

CPPUNIT_TEST_FIXTURE(SdrOfdEditTest, testLinkAnchorRollbackAndRetry)
{
    // The sample has a cross-page destination on page 1, so a conversion writes
    // an "OFD destination" anchor into the target page and consumes a
    // destination name.
    SdDrawDocument& doc = loadOfd(u"ofd/deferred-edit-links.ofd"_ustr);
    auto* shell = doc.GetDocSh();
    auto* controller = doc.GetOfdFastDocument();
    CPPUNIT_ASSERT(controller);
    shell->SetReadOnlyUI(false);
    controller->SetEditMode(true);
    auto* source = doc.GetSdPage(0, PageKind::Standard);
    auto* destination = doc.GetSdPage(1, PageKind::Standard);
    rtl::Reference<SdrObject> preview = source->GetObj(0);
    CPPUNIT_ASSERT_EQUAL(size_t(1), objectCount(*destination));
    SdrView view(doc);
    comphelper::ScopeGuard forget([&] { controller->ForgetView(view); });
    view.ShowSdrPage(source);

    controller->FailNextConversionForTest(0);
    controller->RequestCurrentPage(view);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(120);
    while (controller->GetEditState(view) != sd::OfdFastDocument::EditState::Failed
           && std::chrono::steady_clock::now() < deadline)
    {
        Application::Reschedule();
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    CPPUNIT_ASSERT_EQUAL(sd::OfdFastDocument::EditState::Failed,
                         controller->GetEditState(view));
    // The preview is back and the destination anchor was removed again.
    CPPUNIT_ASSERT_EQUAL(size_t(1), objectCount(*source));
    CPPUNIT_ASSERT_EQUAL(preview.get(), source->GetObj(0));
    CPPUNIT_ASSERT_EQUAL(size_t(1), objectCount(*destination));

    // The retry must reuse the destination name of the rolled back attempt.
    controller->RequestCurrentPage(view);
    waitForReady(*controller, view, *source, std::chrono::seconds(120));
    CPPUNIT_ASSERT(objectCount(*source) > 1);
    CPPUNIT_ASSERT_EQUAL(size_t(2), objectCount(*destination));
    const SdrObject* anchor = destination->GetObj(1);
    CPPUNIT_ASSERT_EQUAL(u"OFD destination 1"_ustr, anchor->GetName());
    // The link region carries the click action of the destination.
    bool hasAction = false;
    for (sal_uInt32 index = 0; index < source->GetObjCount(); ++index)
    {
        css::uno::Reference<css::beans::XPropertySet> properties(
            source->GetObj(index)->getUnoShape(), css::uno::UNO_QUERY);
        if (!properties.is())
            continue;
        css::uno::Any value = properties->getPropertyValue(u"OnClick"_ustr);
        css::presentation::ClickAction action = css::presentation::ClickAction_NONE;
        if ((value >>= action) && action == css::presentation::ClickAction_BOOKMARK)
            hasAction = true;
    }
    CPPUNIT_ASSERT(hasAction);
}

CPPUNIT_TEST_FIXTURE(SdrOfdEditTest, testSelfLinkAnchorRollbackAndRetry)
{
    // The sample links page 1 to itself. The destination anchor therefore lives
    // on the page that is being converted, which is the ordering case that a
    // cross-page link does not cover.
    SdDrawDocument& doc = loadOfd(u"ofd/deferred-edit-self.ofd"_ustr);
    auto* shell = doc.GetDocSh();
    auto* controller = doc.GetOfdFastDocument();
    CPPUNIT_ASSERT(controller);
    shell->SetReadOnlyUI(false);
    controller->SetEditMode(true);
    auto* page = doc.GetSdPage(0, PageKind::Standard);
    rtl::Reference<SdrObject> preview = page->GetObj(0);
    SdrView view(doc);
    comphelper::ScopeGuard forget([&] { controller->ForgetView(view); });
    view.ShowSdrPage(page);

    controller->FailNextConversionForTest(0);
    controller->RequestCurrentPage(view);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(120);
    while (controller->GetEditState(view) != sd::OfdFastDocument::EditState::Failed
           && std::chrono::steady_clock::now() < deadline)
    {
        Application::Reschedule();
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    CPPUNIT_ASSERT_EQUAL(sd::OfdFastDocument::EditState::Failed,
                         controller->GetEditState(view));
    // Only the reader preview is left, in particular no destination anchor was
    // restored from the object snapshot.
    CPPUNIT_ASSERT_EQUAL(size_t(1), objectCount(*page));
    CPPUNIT_ASSERT_EQUAL(preview.get(), page->GetObj(0));

    controller->RequestCurrentPage(view);
    waitForReady(*controller, view, *page, std::chrono::seconds(120));
    CPPUNIT_ASSERT(objectCount(*page) > 1);
    // Exactly one destination anchor, reusing the name of the failed attempt.
    sal_uInt16 anchors = 0;
    for (sal_uInt32 index = 0; index < page->GetObjCount(); ++index)
        if (page->GetObj(index)->GetName().startsWith("OFD destination "))
            ++anchors;
    CPPUNIT_ASSERT_EQUAL(sal_uInt16(1), anchors);
    bool bookmarksCurrentPage = false;
    for (sal_uInt32 index = 0; index < page->GetObjCount(); ++index)
    {
        css::uno::Reference<css::beans::XPropertySet> properties(
            page->GetObj(index)->getUnoShape(), css::uno::UNO_QUERY);
        if (!properties.is())
            continue;
        css::uno::Any value = properties->getPropertyValue(u"Bookmark"_ustr);
        OUString bookmark;
        if ((value >>= bookmark) && bookmark == u"#OFD destination 1"_ustr)
            bookmarksCurrentPage = true;
    }
    CPPUNIT_ASSERT(bookmarksCurrentPage);
}

// The OFD reader renders a page exactly like the edit conversion, so a clip
// that only exists as <Clips> geometry, and a clip on a transformed image, both
// have to stay visible in the same area after the page is materialized. The
// sample is written by sd/source/filter/ofd/validation/make-ofd-clip-sample.py.
CPPUNIT_TEST_FIXTURE(SdrOfdEditTest, testClipShapesKeepTheReaderClip)
{
    SdDrawDocument& doc = loadOfd(u"ofd/clip-shapes.ofd"_ustr);
    auto* shell = doc.GetDocSh();
    CPPUNIT_ASSERT(shell);
    auto* controller = doc.GetOfdFastDocument();
    CPPUNIT_ASSERT(controller);
    CPPUNIT_ASSERT_EQUAL(sal_uInt16(3), doc.GetSdPageCount(PageKind::Standard));
    shell->SetReadOnlyUI(false);
    controller->SetEditMode(true);
    SdrView view(doc);
    comphelper::ScopeGuard forget([&] { controller->ForgetView(view); });

    // Page 1: the six squares, one of them removed by its clip area.
    auto* paths = doc.GetSdPage(0, PageKind::Standard);
    view.ShowSdrPage(paths);
    controller->RequestCurrentPage(view);
    waitForReady(*controller, view, *paths, std::chrono::seconds(120));
    CPPUNIT_ASSERT_EQUAL(size_t(5), objectCount(*paths));
    {
        // Only the non-rectangular clip keeps the lower left triangle, so the
        // opposite corner has to be outside the materialized geometry.
        auto* clipped = dynamic_cast<SdrPathObj*>(paths->GetObj(0));
        CPPUNIT_ASSERT(clipped);
        const basegfx::B2DPolyPolygon& geometry = clipped->GetPathPoly();
        CPPUNIT_ASSERT(basegfx::utils::isInside(geometry, basegfx::B2DPoint(1200, 1200)));
        CPPUNIT_ASSERT(!basegfx::utils::isInside(geometry, basegfx::B2DPoint(2900, 1900)));
        // Half of the 20 x 20 mm square; getArea returns twice the area.
        CPPUNIT_ASSERT_DOUBLES_EQUAL(4000000.0, basegfx::utils::getArea(geometry), 40000.0);
    }
    {
        // The rectangle clip keeps the upper half through the same path.
        auto* clipped = dynamic_cast<SdrPathObj*>(paths->GetObj(1));
        CPPUNIT_ASSERT(clipped);
        assertRect(clipped->GetCurrentBoundRect(), 4000, 1000, 2000, 1000);
        // Fill and stroke of the square with two clip elements end up in one
        // group, and the group stays inside the second clip.
        auto* group = dynamic_cast<SdrObjGroup*>(paths->GetObj(3));
        CPPUNIT_ASSERT(group);
        const tools::Rectangle inside = group->GetCurrentBoundRect();
        CPPUNIT_ASSERT(inside.Left() >= 1000 && inside.Top() >= 4000);
        CPPUNIT_ASSERT(inside.Right() <= 3000 && inside.Bottom() <= 5500);
    }

    // Page 2: images. The plain image keeps the bitmap fill of the reading
    // path, the transformed images keep their placement and crop.
    auto* images = doc.GetSdPage(1, PageKind::Standard);
    view.ShowSdrPage(images);
    controller->RequestCurrentPage(view);
    waitForReady(*controller, view, *images, std::chrono::seconds(120));
    // The image whose clip area lies beside it is dropped instead of being
    // inserted unclipped, so five of the six images are left.
    CPPUNIT_ASSERT_EQUAL(size_t(5), objectCount(*images));
    {
        auto* plain = dynamic_cast<SdrPathObj*>(images->GetObj(0));
        CPPUNIT_ASSERT(plain);
        CPPUNIT_ASSERT(isBitmapFill(*plain));
        assertRect(plain->GetCurrentBoundRect(), 500, 4500, 2000, 500);
    }
    {
        // Scaled image clipped to its right half: an image object placed at the
        // visible part with a 50% source crop, not the whole image.
        auto* cropped = dynamic_cast<SdrGrafObj*>(images->GetObj(1));
        CPPUNIT_ASSERT(cropped);
        assertRect(cropped->GetCurrentBoundRect(), 4000, 4500, 500, 2000);
        const SdrGrafCropItem& crop = cropped->GetMergedItem(SDRATTR_GRAFCROP);
        CPPUNIT_ASSERT(crop.GetLeft() > 0);
        CPPUNIT_ASSERT_EQUAL(sal_Int32(0), crop.GetRight());
        CPPUNIT_ASSERT_EQUAL(sal_Int32(0), crop.GetTop());
        CPPUNIT_ASSERT_EQUAL(sal_Int32(0), crop.GetBottom());
    }
    {
        // Rotated image clipped to its top half: the rotation stays, the crop
        // removes the other half.
        auto* cropped = dynamic_cast<SdrGrafObj*>(images->GetObj(2));
        CPPUNIT_ASSERT(cropped);
        assertRect(cropped->GetCurrentBoundRect(), 5500, 4500, 500, 1000);
        const SdrGrafCropItem& crop = cropped->GetMergedItem(SDRATTR_GRAFCROP);
        CPPUNIT_ASSERT(crop.GetBottom() > 0);
        CPPUNIT_ASSERT_EQUAL(sal_Int32(0), crop.GetTop());
    }
    {
        // A triangle clip on a rotated image cannot be a source crop. The page
        // keeps the exact visible outline with the pixels baked into it.
        auto* clipped = dynamic_cast<SdrPathObj*>(images->GetObj(3));
        CPPUNIT_ASSERT(clipped);
        CPPUNIT_ASSERT(isBitmapFill(*clipped));
        assertRect(clipped->GetCurrentBoundRect(), 6538, 5000, 1262, 800, 30);
        // The visible part is about half of the 10 x 10 mm image; getArea
        // returns twice the area.
        CPPUNIT_ASSERT_DOUBLES_EQUAL(982544.0,
                                     basegfx::utils::getArea(clipped->GetPathPoly()), 20000.0);
    }
    {
        // An image without a clip keeps its placement and needs no crop.
        auto* plain = dynamic_cast<SdrGrafObj*>(images->GetObj(4));
        CPPUNIT_ASSERT(plain);
        assertRect(plain->GetCurrentBoundRect(), 500, 2500, 1000, 1500);
        const SdrGrafCropItem& crop = plain->GetMergedItem(SDRATTR_GRAFCROP);
        CPPUNIT_ASSERT_EQUAL(sal_Int32(0), crop.GetLeft());
        CPPUNIT_ASSERT_EQUAL(sal_Int32(0), crop.GetRight());
    }

    // Page 3 still shows the reader preview, so exporting has to materialize it
    // first. Skipped objects must not abort that conversion.
    CPPUNIT_ASSERT_EQUAL(sal_uInt16(1), controller->GetPendingPageCount());
    uno::Reference<view::XRenderable> renderable(mxComponent, uno::UNO_QUERY_THROW);
    uno::Any selection;
    selection <<= mxComponent;
    const uno::Sequence<beans::PropertyValue> options{
        comphelper::makePropertyValue(u"MaterializeDeferredPages"_ustr, true),
        comphelper::makePropertyValue(u"PerPageSize"_ustr, true)
    };
    CPPUNIT_ASSERT_EQUAL(sal_Int32(3), renderable->getRendererCount(selection, options));
    CPPUNIT_ASSERT_EQUAL(sal_uInt16(0), controller->GetPendingPageCount());
    auto* band = doc.GetSdPage(2, PageKind::Standard);
    CPPUNIT_ASSERT_EQUAL(size_t(1), objectCount(*band));
    auto* clipped = dynamic_cast<SdrPathObj*>(band->GetObj(0));
    CPPUNIT_ASSERT(clipped);
    assertRect(clipped->GetCurrentBoundRect(), 1000, 1500, 3000, 1000);
    CPPUNIT_ASSERT(!shell->IsModified());
}

CPPUNIT_TEST_FIXTURE(SdrOfdEditTest, testConversionTiming)
{
    // Local measurement entry point: LO_OFD_PERF_FILE points at a sample outside
    // the test data, for example the 10 page acceptance document.
    const char* sample = std::getenv("LO_OFD_PERF_FILE");
    if (!sample || !*sample)
        return;
    loadWithParams(OUString::fromUtf8("file://") + OUString::fromUtf8(sample),
                   comphelper::InitPropertySequence(
                       { { "FilterName", uno::Any(OUString::fromUtf8("draw_ofd_import")) },
                         { "ReadOnly", uno::Any(false) } }));
    auto* model = dynamic_cast<SdXImpressDocument*>(mxComponent.get());
    CPPUNIT_ASSERT(model);
    SdDrawDocument& doc = *model->GetDocShell()->GetDoc();
    auto* controller = doc.GetOfdFastDocument();
    CPPUNIT_ASSERT(controller);
    const sal_uInt16 count = doc.GetSdPageCount(PageKind::Standard);
    CPPUNIT_ASSERT(count > 1);
    sal_uInt16 pageIndex = count - 1;
    if (const char* requested = std::getenv("LO_OFD_PERF_PAGE"))
    {
        const int value = std::atoi(requested);
        if (value >= 1 && value <= int(count))
            pageIndex = sal_uInt16(value - 1);
    }
    auto* page = doc.GetSdPage(pageIndex, PageKind::Standard);
    SdrView view(doc);
    comphelper::ScopeGuard forget([&] { controller->ForgetView(view); });
    view.ShowSdrPage(page);
    doc.GetDocSh()->SetReadOnlyUI(false);
    controller->SetEditMode(true);
    const auto started = std::chrono::steady_clock::now();
    controller->RequestCurrentPage(view);
    waitForReady(*controller, view, *page, std::chrono::seconds(300));
    const auto readyMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                             std::chrono::steady_clock::now() - started)
                             .count();
    const auto saveStarted = std::chrono::steady_clock::now();
    CPPUNIT_ASSERT(controller->PrepareForSave());
    const auto saveMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                            std::chrono::steady_clock::now() - saveStarted)
                            .count();
    std::cerr << "ofd timing: pages=" << count << " page=" << pageIndex + 1
              << " page_ready_ms=" << readyMs
              << " remaining_pages_ms=" << saveMs << std::endl;
    CPPUNIT_ASSERT_EQUAL(sal_uInt16(0), controller->GetPendingPageCount());
}

CPPUNIT_PLUGIN_IMPLEMENT();
