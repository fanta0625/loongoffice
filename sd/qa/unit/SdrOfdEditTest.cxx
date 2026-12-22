/* -*- Mode: C++; tab-width: 4; indent-tabs-mode: nil; c-basic-offset: 4 -*- */
/*
 * This file is part of the LibreOffice project.
 *
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */

#include <test/unoapi_test.hxx>
#include <unotest/macros_test.hxx>

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <iostream>
#include <sstream>
#include <thread>
#include <vector>

#include <boost/property_tree/json_parser.hpp>
#include <boost/property_tree/ptree.hpp>

#include <comphelper/propertysequence.hxx>
#include <comphelper/propertyvalue.hxx>
#include <unotools/tempfile.hxx>

#include <sfx2/dispatch.hxx>
#include <sfx2/docfile.hxx>
#include <sfx2/shell.hxx>
#include <sfx2/sfxsids.hrc>
#include <sfx2/viewfrm.hxx>
#include <svl/stritem.hxx>
#include <svl/intitem.hxx>
#include <tools/degree.hxx>
#include <tools/urlobj.hxx>

#include <svx/svdorect.hxx>
#include <svx/svdograf.hxx>
#include <svx/svdogrp.hxx>
#include <svx/svdopath.hxx>
#include <svx/svdotext.hxx>
#include <svx/sdgcpitm.hxx>
#include <svx/xfillit0.hxx>
#include <svx/svdview.hxx>
#include <svx/svdpagv.hxx>
#include <vcl/svapp.hxx>

#include <basegfx/polygon/b2dpolypolygon.hxx>
#include <basegfx/polygon/b2dpolypolygontools.hxx>

#include <DrawDocShell.hxx>
#include <OfdFastDocument.hxx>
#include <app.hrc>
#include <com/sun/star/awt/FontSlant.hpp>
#include <com/sun/star/awt/Point.hpp>
#include <com/sun/star/awt/Size.hpp>
#include <com/sun/star/beans/XPropertySet.hpp>
#include <com/sun/star/drawing/XDrawPage.hpp>
#include <com/sun/star/drawing/XDrawPageDuplicator.hpp>
#include <com/sun/star/drawing/XDrawPages.hpp>
#include <com/sun/star/drawing/XDrawPagesSupplier.hpp>
#include <com/sun/star/drawing/XDrawView.hpp>
#include <com/sun/star/drawing/XShape.hpp>
#include <com/sun/star/frame/XController.hpp>
#include <com/sun/star/frame/XModel.hpp>
#include <com/sun/star/lang/XMultiServiceFactory.hpp>
#include <com/sun/star/presentation/ClickAction.hpp>
#include <com/sun/star/text/XText.hpp>
#include <com/sun/star/view/XRenderable.hpp>
#include <com/sun/star/view/XSelectionSupplier.hpp>
#include <drawdoc.hxx>
#include <sdoffilter.hxx>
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

// The character weight and posture of a converted OFD text object. The import
// writes them as character items on the run, so the UNO shape exposes the same
// values the user sees in the character dialog.
void assertOfdCharStyle(SdrObject& rObject, float expectedWeight,
                        awt::FontSlant expectedPosture)
{
    uno::Reference<beans::XPropertySet> properties(rObject.getUnoShape(), uno::UNO_QUERY_THROW);
    float weight = 0;
    CPPUNIT_ASSERT(properties->getPropertyValue(u"CharWeight"_ustr) >>= weight);
    CPPUNIT_ASSERT_EQUAL(expectedWeight, weight);
    awt::FontSlant posture = awt::FontSlant_NONE;
    CPPUNIT_ASSERT(properties->getPropertyValue(u"CharPosture"_ustr) >>= posture);
    CPPUNIT_ASSERT_EQUAL(expectedPosture, posture);
}

// Identifies the Draw content of one OFD page independently of its position in
// the document. Destination anchors are cross page link metadata and are left
// out, so a page keeps its signature no matter when its links were written.
struct PageSignature
{
    size_t Objects = 0;
    sal_Int64 Area = 0;

    bool operator==(const PageSignature& other) const
    {
        return Objects == other.Objects && Area == other.Area;
    }
};

std::ostream& operator<<(std::ostream& stream, const PageSignature& signature)
{
    return stream << signature.Objects << " objects, area " << signature.Area;
}

PageSignature pageSignature(const SdrPage& page)
{
    PageSignature result;
    tools::Rectangle bounds;
    for (sal_uInt32 index = 0; index < page.GetObjCount(); ++index)
    {
        const SdrObject* object = page.GetObj(index);
        if (object->GetName().startsWith("OFD destination "))
            continue;
        ++result.Objects;
        bounds.Union(object->GetCurrentBoundRect());
    }
    result.Area = sal_Int64(bounds.GetWidth()) * bounds.GetHeight();
    return result;
}

// Number of invisible destination anchors of one page.
sal_uInt16 anchorCount(const SdrPage& page)
{
    sal_uInt16 count = 0;
    for (sal_uInt32 index = 0; index < page.GetObjCount(); ++index)
        if (page.GetObj(index)->GetName().startsWith("OFD destination "))
            ++count;
    return count;
}

// The internal link of a page: how many objects jump and where they jump to.
// The action type is looked at separately because an ODG stores a bookmark as a
// hyperlink, which reads back as a document action with the same target name.
struct LinkAction
{
    size_t Objects = 0;
    size_t BookmarkActions = 0;
    OUString Bookmark;
};

// The name a bookmark points at, without the '#' a jump URL uses.
OUString bookmarkName(const OUString& rBookmark)
{
    return rBookmark.startsWith("#") ? rBookmark.copy(1) : rBookmark;
}

// The target name as the jump resolves it: the stored same document fragment is
// the URI encoded form of the page or object name (SID_JUMPTOMARK decodes it
// before DrawDocShell::GotoBookmark looks the name up).
OUString resolvedBookmarkName(const OUString& rBookmark)
{
    return INetURLObject::decode(bookmarkName(rBookmark),
                                 INetURLObject::DecodeMechanism::WithCharset);
}

// The bookmark property of an object as it is stored in the model. Unlike
// linkAction() this keeps the fragment marker of a same document link, which is
// the part the dispatcher keys on.
OUString rawBookmark(SdrObject& rObject)
{
    uno::Reference<beans::XPropertySet> properties(rObject.getUnoShape(), uno::UNO_QUERY);
    CPPUNIT_ASSERT(properties.is());
    OUString bookmark;
    CPPUNIT_ASSERT(properties->getPropertyValue(u"Bookmark"_ustr) >>= bookmark);
    return bookmark;
}

// The object of a page that carries a click action with a bookmark target: the
// link area of the OFD importer or a shape the user gave an action.
SdrObject* bookmarkObject(SdrPage& page)
{
    for (sal_uInt32 index = 0; index < page.GetObjCount(); ++index)
    {
        SdrObject* object = page.GetObj(index);
        uno::Reference<beans::XPropertySet> properties(object->getUnoShape(), uno::UNO_QUERY);
        if (!properties.is())
            continue;
        presentation::ClickAction action = presentation::ClickAction_NONE;
        if (!(properties->getPropertyValue(u"OnClick"_ustr) >>= action)
            || (action != presentation::ClickAction_BOOKMARK
                && action != presentation::ClickAction_DOCUMENT))
            continue;
        OUString bookmark;
        properties->getPropertyValue(u"Bookmark"_ustr) >>= bookmark;
        if (!bookmark.isEmpty())
            return object;
    }
    return nullptr;
}

// Adds a shape with a bookmark action the way the action dialog writes it: as
// the UNO properties of a shape that is already part of the page.
uno::Reference<beans::XPropertySet> addBookmarkShape(
    const uno::Reference<drawing::XDrawPagesSupplier>& supplier, sal_Int32 pageIndex,
    const OUString& name, const OUString& bookmark)
{
    uno::Reference<drawing::XDrawPages> pages = supplier->getDrawPages();
    CPPUNIT_ASSERT(pages.is());
    uno::Reference<drawing::XDrawPage> page;
    CPPUNIT_ASSERT(pages->getByIndex(pageIndex) >>= page);
    uno::Reference<lang::XMultiServiceFactory> factory(supplier, uno::UNO_QUERY_THROW);
    uno::Reference<drawing::XShape> shape(
        factory->createInstance(u"com.sun.star.drawing.RectangleShape"_ustr),
        uno::UNO_QUERY_THROW);
    shape->setPosition(awt::Point(2000, 2000));
    shape->setSize(awt::Size(3000, 2000));
    page->add(shape);
    uno::Reference<beans::XPropertySet> properties(shape, uno::UNO_QUERY_THROW);
    properties->setPropertyValue(u"Name"_ustr, uno::Any(name));
    properties->setPropertyValue(u"OnClick"_ustr,
                                uno::Any(presentation::ClickAction_BOOKMARK));
    properties->setPropertyValue(u"Bookmark"_ustr, uno::Any(bookmark));
    return properties;
}

// Replays the dispatch of a Draw shape click. A shape hyperlink is followed
// through SdrView/FuSelection, which reports the UrlField hit and executes
// SID_OPENDOC with the hyperlink as the file name; SfxApplication turns a
// same document fragment into a jump inside this document. The view starts on
// `rStartPage`; the returned page is the one the view shows afterwards.
uno::Reference<drawing::XDrawPage>
followShapeLink(SfxViewFrame& frame, const uno::Reference<frame::XModel>& rModel,
                const uno::Reference<drawing::XDrawPage>& rStartPage, const OUString& rURL)
{
    // The controller of this very frame, not of whichever view is current.
    uno::Reference<frame::XController> controller = frame.GetFrame().GetController();
    CPPUNIT_ASSERT(controller.is());
    CPPUNIT_ASSERT(controller == rModel->getCurrentController());
    uno::Reference<drawing::XDrawView> drawView(controller, uno::UNO_QUERY_THROW);
    drawView->setCurrentPage(rStartPage);
    pump(50);
    CPPUNIT_ASSERT(rStartPage == drawView->getCurrentPage());

    SfxStringItem aUrl(SID_FILE_NAME, rURL);
    SfxStringItem aReferer(SID_REFERER, frame.GetObjectShell()->GetMedium()->GetName());
    SfxBoolItem aBrowsing(SID_BROWSE, true);
    SfxFrameItem aFrameItem(SID_DOCFRAME, &frame);
    frame.GetDispatcher()->ExecuteList(SID_OPENDOC,
                                      SfxCallMode::ASYNCHRON | SfxCallMode::RECORD,
                                      { &aUrl, &aFrameItem, &aBrowsing, &aReferer });
    for (int attempt = 0; attempt < 100 && rStartPage == drawView->getCurrentPage(); ++attempt)
        pump(20);
    return drawView->getCurrentPage();
}

// Reads one stream of a stored package as text, so the test can check what the
// ODG really contains.
OString readPackageStream(const OUString& rURL, const OUString& rName)
{
    std::unique_ptr<SvStream> stream = unotest::MacrosTest::parseExportStream(rURL, rName);
    CPPUNIT_ASSERT(stream);
    const sal_uInt64 size = stream->remainingSize();
    std::vector<char> buffer(size_t(size) + 1);
    if (size)
        stream->ReadBytes(buffer.data(), size_t(size));
    return OString(buffer.data(), size_t(size));
}

LinkAction linkAction(SdrPage& page)
{
    LinkAction result;
    for (sal_uInt32 index = 0; index < page.GetObjCount(); ++index)
    {
        uno::Reference<beans::XPropertySet> properties(page.GetObj(index)->getUnoShape(),
                                                      uno::UNO_QUERY);
        if (!properties.is())
            continue;
        presentation::ClickAction action = presentation::ClickAction_NONE;
        if (!(properties->getPropertyValue(u"OnClick"_ustr) >>= action)
            || action == presentation::ClickAction_NONE)
            continue;
        OUString bookmark;
        properties->getPropertyValue(u"Bookmark"_ustr) >>= bookmark;
        if (bookmark.isEmpty())
            continue;
        ++result.Objects;
        if (action == presentation::ClickAction_BOOKMARK)
            ++result.BookmarkActions;
        if (result.Bookmark.isEmpty())
            result.Bookmark = bookmarkName(bookmark);
    }
    return result;
}

// The page that carries the named object. Bookmark targets are object names, so
// this is how a stored link or navigator entry is resolved after a reload.
SdPage* pageWithObject(SdDrawDocument& doc, const OUString& name)
{
    if (name.isEmpty())
        return nullptr;
    for (sal_uInt16 index = 0; index < doc.GetSdPageCount(PageKind::Standard); ++index)
    {
        auto* page = doc.GetSdPage(index, PageKind::Standard);
        for (sal_uInt32 object = 0; object < page->GetObjCount(); ++object)
            if (page->GetObj(object)->GetName() == name)
                return page;
    }
    return nullptr;
}

struct NavigationEntry
{
    OUString Title;
    unsigned Depth = 0;
    OUString Target;
};

bool hasNavigation(SdDrawDocument& doc)
{
    auto* shell = doc.GetDocSh();
    if (!shell)
        return false;
    uno::Reference<beans::XPropertySet> properties(
        shell->getDocProperties()->getUserDefinedProperties(), uno::UNO_QUERY);
    return properties.is()
           && properties->getPropertySetInfo()->hasPropertyByName(sd::OFD_NAVIGATION_PROPERTY);
}

// Reads back the outline the OFD reader writes for the navigator.
std::vector<NavigationEntry> readNavigation(SdDrawDocument& doc)
{
    std::vector<NavigationEntry> entries;
    CPPUNIT_ASSERT(hasNavigation(doc));
    uno::Reference<beans::XPropertySet> properties(
        doc.GetDocSh()->getDocProperties()->getUserDefinedProperties(), uno::UNO_QUERY_THROW);
    OUString json;
    properties->getPropertyValue(sd::OFD_NAVIGATION_PROPERTY) >>= json;
    CPPUNIT_ASSERT(!json.isEmpty());
    boost::property_tree::ptree parsed;
    std::istringstream input(OUStringToOString(json, RTL_TEXTENCODING_UTF8).getStr());
    boost::property_tree::read_json(input, parsed);
    const auto found = parsed.get_child_optional("entries");
    if (!found)
        return entries;
    for (const auto& [key, entry] : *found)
        entries.push_back({ OUString::fromUtf8(entry.get<std::string>("title", "")),
                            entry.get<unsigned>("depth", 0),
                            OUString::fromUtf8(entry.get<std::string>("target", "")) });
    return entries;
}

// Position of a page in the interleaved page list of the document.
sal_uInt16 pageListIndex(const SdDrawDocument& doc, const SdrPage* page)
{
    for (sal_uInt16 index = 0; index < doc.GetPageCount(); ++index)
        if (doc.GetPage(index) == page)
            return index;
    CPPUNIT_FAIL("page is not part of the document");
    return 0;
}

// Deletes one Draw page through the UNO API, which is what the page panel does.
void removePage(drawing::XDrawPages& pages, sal_Int32 index)
{
    uno::Reference<drawing::XDrawPage> page;
    CPPUNIT_ASSERT(pages.getByIndex(index) >>= page);
    CPPUNIT_ASSERT(page.is());
    pages.remove(page);
}

// Moves the standard page at `from` to position `to`, keeping its notes page
// directly behind it. This is the interleaved page list Draw stores.
void moveStandardPage(SdDrawDocument& doc, sal_uInt16 from, sal_uInt16 to)
{
    CPPUNIT_ASSERT(from != to);
    SdPage* page = doc.GetSdPage(from, PageKind::Standard);
    CPPUNIT_ASSERT(page);
    SdrPage* notes = doc.GetSdPage(from, PageKind::Notes);
    doc.SdrModel::MovePage(pageListIndex(doc, page), to * 2 + 1);
    if (notes)
        doc.SdrModel::MovePage(pageListIndex(doc, notes), pageListIndex(doc, page) + 1);
}

// Adds a normal Draw shape to a new page in the middle of the document, which is
// what the user does before saving the edited session.
void insertPageWithMarker(const uno::Reference<drawing::XDrawPagesSupplier>& supplier,
                          sal_Int32 position, const OUString& name)
{
    uno::Reference<drawing::XDrawPages> pages = supplier->getDrawPages();
    CPPUNIT_ASSERT(pages.is());
    uno::Reference<drawing::XDrawPage> inserted = pages->insertNewByIndex(position);
    CPPUNIT_ASSERT(inserted.is());
    uno::Reference<lang::XMultiServiceFactory> factory(supplier, uno::UNO_QUERY_THROW);
    uno::Reference<drawing::XShape> shape(
        factory->createInstance(u"com.sun.star.drawing.RectangleShape"_ustr),
        uno::UNO_QUERY_THROW);
    shape->setPosition(awt::Point(1000, 1000));
    shape->setSize(awt::Size(2000, 1500));
    uno::Reference<beans::XPropertySet> properties(shape, uno::UNO_QUERY_THROW);
    properties->setPropertyValue(u"Name"_ustr, uno::Any(name));
    inserted->add(shape);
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
    auto* controller = sd::GetOfdFastDocument(doc);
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
    CPPUNIT_ASSERT(!sd::GetOfdFastDocument(document));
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
    auto* controller = sd::GetOfdFastDocument(doc);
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
    auto* controller = sd::GetOfdFastDocument(doc);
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
    auto* controller = sd::GetOfdFastDocument(doc);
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
    CPPUNIT_ASSERT(sd::GetOfdFastDocument(reopened));
    for (sal_uInt16 index = 0; index < pages; ++index)
        CPPUNIT_ASSERT_EQUAL(size_t(1),
                             objectCount(*reopened.GetSdPage(index, PageKind::Standard)));
}

CPPUNIT_TEST_FIXTURE(SdrOfdEditTest, testFailedConversionRollsBackAndRetries)
{
    SdDrawDocument& doc = loadOfd(u"ofd/deferred-edit.ofd"_ustr);
    auto* shell = doc.GetDocSh();
    auto* controller = sd::GetOfdFastDocument(doc);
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
    auto* controller = sd::GetOfdFastDocument(doc);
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
    auto* controller = sd::GetOfdFastDocument(doc);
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
        // The action holds the plain name; the '#' is added when a jump URL
        // is built.
        if ((value >>= bookmark) && bookmark == u"OFD destination 1"_ustr)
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
    auto* controller = sd::GetOfdFastDocument(doc);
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
    auto* controller = sd::GetOfdFastDocument(doc);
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

// The save barrier has to store the document in its current Draw page order. It
// used to reject any page count change, so adding, deleting or reordering pages
// made saving impossible even when every page was converted already. Saving a
// second time in the same session must work as well.
CPPUNIT_TEST_FIXTURE(SdrOfdEditTest, testSaveAfterPageStructureChanges)
{
    SdDrawDocument& doc = loadOfd(u"ofd/deferred-edit.ofd"_ustr);
    auto* shell = doc.GetDocSh();
    CPPUNIT_ASSERT(shell);
    auto* controller = sd::GetOfdFastDocument(doc);
    CPPUNIT_ASSERT(controller);
    CPPUNIT_ASSERT_EQUAL(sal_uInt16(4), doc.GetSdPageCount(PageKind::Standard));

    // The session was materialized before, so nothing is pending any more.
    CPPUNIT_ASSERT(controller->PrepareForSave());
    CPPUNIT_ASSERT_EQUAL(sal_uInt16(0), controller->GetPendingPageCount());
    // Editing a converted session is allowed, exactly like after the edit command.
    shell->SetReadOnlyUI(false);
    controller->SetEditMode(true);
    std::vector<PageSignature> signatures;
    for (sal_uInt16 index = 0; index < 4; ++index)
    {
        SdPage* page = doc.GetSdPage(index, PageKind::Standard);
        CPPUNIT_ASSERT(objectCount(*page) > 1);
        page->GetObj(0)->SetTitle(u"OFD page marker "_ustr + OUString::number(index + 1));
        signatures.push_back(pageSignature(*page));
    }
    shell->SetModified(true);

    utl::TempFileNamed temp;
    temp.EnableKillingFile();
    const OUString url = temp.GetURL();
    uno::Reference<frame::XStorable> storable(mxComponent, uno::UNO_QUERY_THROW);

    // A new page behind the second page: the page count no longer matches the
    // import. `insertNewByIndex` inserts after the given page, so the order is
    // [page1, page2, new, page3, page4].
    uno::Reference<drawing::XDrawPagesSupplier> supplier(mxComponent, uno::UNO_QUERY_THROW);
    insertPageWithMarker(supplier, 1, u"New page marker"_ustr);
    CPPUNIT_ASSERT_EQUAL(sal_uInt16(5), doc.GetSdPageCount(PageKind::Standard));
    storable->storeAsURL(
        url, comphelper::InitPropertySequence(
                 { { "FilterName", uno::Any(OUString::fromUtf8("draw8")) } }));
    CPPUNIT_ASSERT_EQUAL(sal_uInt16(0), controller->GetPendingPageCount());
    CPPUNIT_ASSERT(!shell->IsModified());
    CPPUNIT_ASSERT_EQUAL(signatures[0], pageSignature(*doc.GetSdPage(0, PageKind::Standard)));
    CPPUNIT_ASSERT_EQUAL(signatures[1], pageSignature(*doc.GetSdPage(1, PageKind::Standard)));
    CPPUNIT_ASSERT_EQUAL(size_t(1), objectCount(*doc.GetSdPage(2, PageKind::Standard)));
    CPPUNIT_ASSERT_EQUAL(signatures[2], pageSignature(*doc.GetSdPage(3, PageKind::Standard)));
    CPPUNIT_ASSERT_EQUAL(signatures[3], pageSignature(*doc.GetSdPage(4, PageKind::Standard)));

    // Delete the first OFD page and move the last OFD page behind the remaining
    // second one: [page2, new, page3, page4] -> [page2, page4, new, page3]. The
    // page count matches the import again, so a save must still write the current
    // order instead of re-binding the pages by position.
    uno::Reference<drawing::XDrawPages> pages = supplier->getDrawPages();
    removePage(*pages, 0);
    CPPUNIT_ASSERT_EQUAL(sal_uInt16(4), doc.GetSdPageCount(PageKind::Standard));
    moveStandardPage(doc, 3, 1);
    shell->SetModified(true);
    storable->store();
    CPPUNIT_ASSERT_EQUAL(sal_uInt16(0), controller->GetPendingPageCount());
    CPPUNIT_ASSERT(!shell->IsModified());
    CPPUNIT_ASSERT_EQUAL(signatures[1], pageSignature(*doc.GetSdPage(0, PageKind::Standard)));
    CPPUNIT_ASSERT_EQUAL(signatures[3], pageSignature(*doc.GetSdPage(1, PageKind::Standard)));
    CPPUNIT_ASSERT_EQUAL(size_t(1), objectCount(*doc.GetSdPage(2, PageKind::Standard)));
    CPPUNIT_ASSERT_EQUAL(signatures[2], pageSignature(*doc.GetSdPage(3, PageKind::Standard)));

    // The saved file has the same page order, content and user edits.
    loadFromURL(url);
    auto* reloaded = dynamic_cast<SdXImpressDocument*>(mxComponent.get());
    CPPUNIT_ASSERT(reloaded);
    SdDrawDocument& document = *reloaded->GetDocShell()->GetDoc();
    CPPUNIT_ASSERT(!sd::GetOfdFastDocument(document));
    CPPUNIT_ASSERT_EQUAL(sal_uInt16(4), document.GetSdPageCount(PageKind::Standard));
    CPPUNIT_ASSERT_EQUAL(signatures[1], pageSignature(*document.GetSdPage(0, PageKind::Standard)));
    CPPUNIT_ASSERT_EQUAL(u"OFD page marker 2"_ustr,
                         document.GetSdPage(0, PageKind::Standard)->GetObj(0)->GetTitle());
    CPPUNIT_ASSERT_EQUAL(signatures[3], pageSignature(*document.GetSdPage(1, PageKind::Standard)));
    CPPUNIT_ASSERT_EQUAL(u"OFD page marker 4"_ustr,
                         document.GetSdPage(1, PageKind::Standard)->GetObj(0)->GetTitle());
    auto* inserted = document.GetSdPage(2, PageKind::Standard);
    CPPUNIT_ASSERT_EQUAL(size_t(1), objectCount(*inserted));
    CPPUNIT_ASSERT_EQUAL(u"New page marker"_ustr, inserted->GetObj(0)->GetName());
    CPPUNIT_ASSERT_EQUAL(signatures[2], pageSignature(*document.GetSdPage(3, PageKind::Standard)));
    CPPUNIT_ASSERT_EQUAL(u"OFD page marker 3"_ustr,
                         document.GetSdPage(3, PageKind::Standard)->GetObj(0)->GetTitle());
}

// Reordering pages while some of them still show the reader preview: the save
// must convert each preview on the page it belongs to, and a deleted preview must
// not hand its cross page link target over to the page that moves into its place.
CPPUNIT_TEST_FIXTURE(SdrOfdEditTest, testSaveWithPendingPreviewsAfterReorderAndDelete)
{
    // Reference content of the four OFD pages, converted without any edit.
    std::vector<PageSignature> expected;
    {
        SdDrawDocument& control = loadOfd(u"ofd/deferred-edit-links.ofd"_ustr);
        auto* controller = sd::GetOfdFastDocument(control);
        CPPUNIT_ASSERT(controller);
        CPPUNIT_ASSERT(controller->PrepareForSave());
        for (sal_uInt16 index = 0; index < 4; ++index)
            expected.push_back(pageSignature(*control.GetSdPage(index, PageKind::Standard)));
    }

    SdDrawDocument& doc = loadOfd(u"ofd/deferred-edit-links.ofd"_ustr);
    auto* shell = doc.GetDocSh();
    auto* controller = sd::GetOfdFastDocument(doc);
    CPPUNIT_ASSERT(controller);
    SdrView view(doc);
    auto* source = doc.GetSdPage(0, PageKind::Standard);
    // The first page carries the cross page link to page 2.
    view.ShowSdrPage(source);
    shell->SetReadOnlyUI(false);
    controller->SetEditMode(true);
    controller->RequestCurrentPage(view);
    waitForReady(*controller, view, *source, std::chrono::seconds(120));
    CPPUNIT_ASSERT_EQUAL(sal_uInt16(3), controller->GetPendingPageCount());
    auto* target = doc.GetSdPage(1, PageKind::Standard);
    CPPUNIT_ASSERT_EQUAL(sal_uInt16(1), anchorCount(*target));

    // The page the link points at is deleted while it still shows its preview, a
    // new page is added and another preview page is moved into its position. The
    // page count therefore matches the import again: [page1, page3, page4] ->
    // [page1, new, page3, page4] -> [page1, page4, new, page3].
    uno::Reference<drawing::XDrawPagesSupplier> supplier(mxComponent, uno::UNO_QUERY_THROW);
    uno::Reference<drawing::XDrawPages> pages = supplier->getDrawPages();
    removePage(*pages, 1);
    CPPUNIT_ASSERT_EQUAL(sal_uInt16(3), doc.GetSdPageCount(PageKind::Standard));
    insertPageWithMarker(supplier, 0, u"Inserted page"_ustr);
    CPPUNIT_ASSERT_EQUAL(sal_uInt16(4), doc.GetSdPageCount(PageKind::Standard));
    moveStandardPage(doc, 3, 1);
    shell->SetModified(true);
    // Two pages still hold nothing but the reader preview: page 4 and page 3.
    // The deleted page is gone and the inserted page only has its own shape.
    sal_uInt16 previews = 0;
    for (sal_uInt16 index = 0; index < 4; ++index)
    {
        const SdrPage* page = doc.GetSdPage(index, PageKind::Standard);
        if (objectCount(*page) == 1 && page->GetObj(0)->GetName() != u"Inserted page"_ustr)
            ++previews;
    }
    CPPUNIT_ASSERT_EQUAL(sal_uInt16(2), previews);
    // The deleted page took its destination anchor with it, and the page that
    // moved into its position does not inherit the bookmark of the old target.
    CPPUNIT_ASSERT_EQUAL(sal_uInt16(0), anchorCount(*doc.GetSdPage(1, PageKind::Standard)));

    utl::TempFileNamed temp;
    temp.EnableKillingFile();
    const OUString url = temp.GetURL();
    uno::Reference<frame::XStorable> storable(mxComponent, uno::UNO_QUERY_THROW);
    storable->storeAsURL(
        url, comphelper::InitPropertySequence(
                 { { "FilterName", uno::Any(OUString::fromUtf8("draw8")) } }));
    CPPUNIT_ASSERT_EQUAL(sal_uInt16(0), controller->GetPendingPageCount());
    // The remaining previews were converted on their own pages.
    CPPUNIT_ASSERT_EQUAL(expected[0], pageSignature(*doc.GetSdPage(0, PageKind::Standard)));
    CPPUNIT_ASSERT_EQUAL(expected[3], pageSignature(*doc.GetSdPage(1, PageKind::Standard)));
    CPPUNIT_ASSERT_EQUAL(size_t(1), objectCount(*doc.GetSdPage(2, PageKind::Standard)));
    CPPUNIT_ASSERT_EQUAL(expected[2], pageSignature(*doc.GetSdPage(3, PageKind::Standard)));
    CPPUNIT_ASSERT_EQUAL(sal_uInt16(0), anchorCount(*doc.GetSdPage(1, PageKind::Standard)));

    view.HideSdrPage();
    controller->ForgetView(view);
    loadFromURL(url);
    auto* reloaded = dynamic_cast<SdXImpressDocument*>(mxComponent.get());
    CPPUNIT_ASSERT(reloaded);
    SdDrawDocument& document = *reloaded->GetDocShell()->GetDoc();
    CPPUNIT_ASSERT_EQUAL(sal_uInt16(4), document.GetSdPageCount(PageKind::Standard));
    CPPUNIT_ASSERT_EQUAL(expected[0], pageSignature(*document.GetSdPage(0, PageKind::Standard)));
    CPPUNIT_ASSERT_EQUAL(expected[3], pageSignature(*document.GetSdPage(1, PageKind::Standard)));
    CPPUNIT_ASSERT_EQUAL(size_t(1), objectCount(*document.GetSdPage(2, PageKind::Standard)));
    CPPUNIT_ASSERT_EQUAL(expected[2], pageSignature(*document.GetSdPage(3, PageKind::Standard)));
    CPPUNIT_ASSERT_EQUAL(sal_uInt16(0), anchorCount(*document.GetSdPage(1, PageKind::Standard)));
}

// A duplicated page keeps its preview, so it converts from the same OFD page as
// its original. The copy is an ordinary Draw page: it never inherits the page
// identity of the original, so the outline still targets the page it was written
// for instead of the copy that sits right behind it.
CPPUNIT_TEST_FIXTURE(SdrOfdEditTest, testDuplicatedPreviewKeepsTheOriginalNavigationTarget)
{
    SdDrawDocument& doc = loadOfd(u"ofd/deferred-edit-nav.ofd"_ustr);
    auto* shell = doc.GetDocSh();
    auto* controller = sd::GetOfdFastDocument(doc);
    CPPUNIT_ASSERT(controller);
    CPPUNIT_ASSERT_EQUAL(sal_uInt16(4), controller->GetPendingPageCount());
    SdPage* original = doc.GetSdPage(0, PageKind::Standard);

    // Duplicate the first page the way the page panel does. The copy is inserted
    // behind it and still holds nothing but the reader preview of OFD page 1.
    uno::Reference<drawing::XDrawPageDuplicator> duplicator(mxComponent, uno::UNO_QUERY_THROW);
    uno::Reference<drawing::XDrawPagesSupplier> supplier(mxComponent, uno::UNO_QUERY_THROW);
    uno::Reference<drawing::XDrawPage> source;
    CPPUNIT_ASSERT(supplier->getDrawPages()->getByIndex(0) >>= source);
    CPPUNIT_ASSERT(duplicator->duplicate(source).is());
    CPPUNIT_ASSERT_EQUAL(sal_uInt16(5), doc.GetSdPageCount(PageKind::Standard));
    SdPage* copy = doc.GetSdPage(1, PageKind::Standard);
    CPPUNIT_ASSERT(copy != original);
    CPPUNIT_ASSERT(copy->GetUniqueID() != original->GetUniqueID());
    CPPUNIT_ASSERT_EQUAL(size_t(1), objectCount(*copy));
    // The copy is part of the deferred session and counts as pending.
    CPPUNIT_ASSERT_EQUAL(sal_uInt16(5), controller->GetPendingPageCount());

    shell->SetReadOnlyUI(false);
    controller->SetEditMode(true);
    // Saving converts the original and the copy, each on its own page.
    CPPUNIT_ASSERT(controller->PrepareForSave());
    CPPUNIT_ASSERT_EQUAL(sal_uInt16(0), controller->GetPendingPageCount());
    CPPUNIT_ASSERT(objectCount(*original) > 1);
    CPPUNIT_ASSERT(objectCount(*copy) > 1);
    CPPUNIT_ASSERT_EQUAL(pageSignature(*original), pageSignature(*copy));
    // Only the original carries the outline anchor: the copy has no navigation
    // identity of the OFD page it was made from.
    CPPUNIT_ASSERT_EQUAL(sal_uInt16(1), anchorCount(*original));
    CPPUNIT_ASSERT_EQUAL(sal_uInt16(0), anchorCount(*copy));
    const std::vector<NavigationEntry> entries = readNavigation(doc);
    CPPUNIT_ASSERT_EQUAL(size_t(4), entries.size());
    CPPUNIT_ASSERT_EQUAL(original, pageWithObject(doc, entries[0].Target));

    // Both pages are ordinary pages of the stored document, and the outline of
    // the copy still resolves to the original page.
    original->GetObj(0)->SetTitle(u"OFD original page"_ustr);
    copy->GetObj(0)->SetTitle(u"OFD copied page"_ustr);
    shell->SetModified(true);
    utl::TempFileNamed temp;
    temp.EnableKillingFile();
    const OUString url = temp.GetURL();
    uno::Reference<frame::XStorable> storable(mxComponent, uno::UNO_QUERY_THROW);
    storable->storeAsURL(
        url, comphelper::InitPropertySequence(
                 { { "FilterName", uno::Any(OUString::fromUtf8("draw8")) } }));
    CPPUNIT_ASSERT(!shell->IsModified());

    loadFromURL(url);
    auto* reloaded = dynamic_cast<SdXImpressDocument*>(mxComponent.get());
    CPPUNIT_ASSERT(reloaded);
    SdDrawDocument& document = *reloaded->GetDocShell()->GetDoc();
    CPPUNIT_ASSERT(!sd::GetOfdFastDocument(document));
    CPPUNIT_ASSERT_EQUAL(sal_uInt16(5), document.GetSdPageCount(PageKind::Standard));
    CPPUNIT_ASSERT_EQUAL(u"OFD original page"_ustr,
                         document.GetSdPage(0, PageKind::Standard)->GetObj(0)->GetTitle());
    CPPUNIT_ASSERT_EQUAL(u"OFD copied page"_ustr,
                         document.GetSdPage(1, PageKind::Standard)->GetObj(0)->GetTitle());
    const std::vector<NavigationEntry> stored = readNavigation(document);
    CPPUNIT_ASSERT_EQUAL(size_t(4), stored.size());
    SdPage* cover = pageWithObject(document, stored[0].Target);
    CPPUNIT_ASSERT(cover);
    CPPUNIT_ASSERT_EQUAL(document.GetSdPage(0, PageKind::Standard), cover);
    CPPUNIT_ASSERT_EQUAL(u"OFD original page"_ustr, cover->GetObj(0)->GetTitle());
}

// A duplicated target page must not take over the jump of the page it was copied
// from: destination anchors are navigation metadata of one page identity, and a
// bookmark is resolved by object name over the whole document.
CPPUNIT_TEST_FIXTURE(SdrOfdEditTest, testDuplicatedTargetPageKeepsTheOriginalLinkTarget)
{
    SdDrawDocument& doc = loadOfd(u"ofd/deferred-edit-links.ofd"_ustr);
    auto* shell = doc.GetDocSh();
    auto* controller = sd::GetOfdFastDocument(doc);
    CPPUNIT_ASSERT(controller);
    shell->SetReadOnlyUI(false);
    controller->SetEditMode(true);
    auto* source = doc.GetSdPage(0, PageKind::Standard);
    auto* target = doc.GetSdPage(1, PageKind::Standard);
    SdrView view(doc);
    comphelper::ScopeGuard forget([&] { controller->ForgetView(view); });
    view.ShowSdrPage(source);
    controller->RequestCurrentPage(view);
    waitForReady(*controller, view, *source, std::chrono::seconds(120));
    // Converting the linking page wrote the destination anchor into the target
    // page, which still shows its reader preview.
    const LinkAction action = linkAction(*source);
    CPPUNIT_ASSERT_EQUAL(size_t(1), action.Objects);
    CPPUNIT_ASSERT_EQUAL(size_t(1), action.BookmarkActions);
    CPPUNIT_ASSERT(!action.Bookmark.isEmpty());
    CPPUNIT_ASSERT_EQUAL(target, pageWithObject(doc, action.Bookmark));
    CPPUNIT_ASSERT_EQUAL(sal_uInt16(1), anchorCount(*target));

    // Duplicate the still deferred target page and move the copy in front of the
    // original: with an inherited anchor the copy would be the first match.
    uno::Reference<drawing::XDrawPageDuplicator> duplicator(mxComponent, uno::UNO_QUERY_THROW);
    uno::Reference<drawing::XDrawPagesSupplier> supplier(mxComponent, uno::UNO_QUERY_THROW);
    uno::Reference<drawing::XDrawPage> page;
    CPPUNIT_ASSERT(supplier->getDrawPages()->getByIndex(1) >>= page);
    CPPUNIT_ASSERT(duplicator->duplicate(page).is());
    CPPUNIT_ASSERT_EQUAL(sal_uInt16(5), doc.GetSdPageCount(PageKind::Standard));
    SdPage* copy = doc.GetSdPage(2, PageKind::Standard);
    CPPUNIT_ASSERT(copy != target);
    // The copy keeps the reader preview of the target page, but not its anchors.
    CPPUNIT_ASSERT_EQUAL(size_t(1), objectCount(*copy));
    CPPUNIT_ASSERT_EQUAL(sal_uInt16(0), anchorCount(*copy));
    moveStandardPage(doc, 2, 1);
    CPPUNIT_ASSERT_EQUAL(copy, doc.GetSdPage(1, PageKind::Standard));
    CPPUNIT_ASSERT_EQUAL(target, doc.GetSdPage(2, PageKind::Standard));
    shell->SetModified(true);

    // Saving converts the copy and the original; the bookmark keeps pointing at
    // the page it was written for.
    utl::TempFileNamed temp;
    temp.EnableKillingFile();
    const OUString url = temp.GetURL();
    uno::Reference<frame::XStorable> storable(mxComponent, uno::UNO_QUERY_THROW);
    storable->storeAsURL(
        url, comphelper::InitPropertySequence(
                 { { "FilterName", uno::Any(OUString::fromUtf8("draw8")) } }));
    CPPUNIT_ASSERT_EQUAL(sal_uInt16(0), controller->GetPendingPageCount());
    CPPUNIT_ASSERT_EQUAL(sal_uInt16(1), anchorCount(*target));
    CPPUNIT_ASSERT_EQUAL(sal_uInt16(0), anchorCount(*copy));
    CPPUNIT_ASSERT_EQUAL(target, pageWithObject(doc, linkAction(*source).Bookmark));

    // The document below is replaced, so the controller of the old one must not
    // be touched again.
    view.HideSdrPage();
    controller->ForgetView(view);
    forget.dismiss();
    loadFromURL(url);
    auto* reloaded = dynamic_cast<SdXImpressDocument*>(mxComponent.get());
    CPPUNIT_ASSERT(reloaded);
    SdDrawDocument& document = *reloaded->GetDocShell()->GetDoc();
    CPPUNIT_ASSERT(!sd::GetOfdFastDocument(document));
    CPPUNIT_ASSERT_EQUAL(sal_uInt16(5), document.GetSdPageCount(PageKind::Standard));
    const LinkAction stored = linkAction(*document.GetSdPage(0, PageKind::Standard));
    CPPUNIT_ASSERT_EQUAL(size_t(1), stored.Objects);
    SdrObject* linkObject = bookmarkObject(*document.GetSdPage(0, PageKind::Standard));
    CPPUNIT_ASSERT(linkObject);
    // An ODG keeps a bookmark action as a hyperlink, which reads back as a
    // document action. The target is the page that carries the original anchor,
    // not the copy in front of it.
    const OUString storedName = resolvedBookmarkName(stored.Bookmark);
    SdPage* storedTarget = pageWithObject(document, storedName);
    CPPUNIT_ASSERT(storedTarget);
    CPPUNIT_ASSERT_EQUAL(document.GetSdPage(2, PageKind::Standard), storedTarget);
    CPPUNIT_ASSERT_EQUAL(sal_uInt16(0), anchorCount(*document.GetSdPage(1, PageKind::Standard)));

    // Follow the reopened link through the dispatcher path a click uses: a Draw
    // shape is clicked through its hyperlink, so SdrView reports the UrlField hit
    // and FuSelection hands the hyperlink to SID_OPENDOC. The jump has to end on
    // the original target page.
    const OUString storedHyperlink = linkObject->getHyperlink();
    CPPUNIT_ASSERT(!storedHyperlink.isEmpty());
    // The document already has the view frame the desktop created for it; its
    // view is the one the document shell resolves a jump in.
    SfxViewFrame* frame = SfxViewFrame::GetFirst(document.GetDocSh(), false);
    CPPUNIT_ASSERT(frame);
    uno::Reference<frame::XModel> model(mxComponent, uno::UNO_QUERY_THROW);
    uno::Reference<drawing::XDrawPagesSupplier> storedSupplier(model, uno::UNO_QUERY_THROW);
    uno::Reference<drawing::XDrawPages> drawPages = storedSupplier->getDrawPages();
    uno::Reference<drawing::XDrawPage> linkPage;
    CPPUNIT_ASSERT(drawPages->getByIndex(0) >>= linkPage);
    uno::Reference<drawing::XDrawPage> targetPage;
    CPPUNIT_ASSERT(drawPages->getByIndex(2) >>= targetPage);
    uno::Reference<drawing::XDrawPage> clicked
        = followShapeLink(*frame, model, linkPage, storedHyperlink);
    CPPUNIT_ASSERT(linkPage != clicked);
    CPPUNIT_ASSERT(targetPage == clicked);

    // Supplementary evidence: the stored link is a same document fragment, '#'
    // plus the escaped target name, which is what makes the dispatcher jump
    // inside the document instead of opening a relative file.
    const OUString expectedFragment = u"#"_ustr + storedName.replaceAll(u" "_ustr, u"%20"_ustr);
    CPPUNIT_ASSERT_EQUAL(expectedFragment, storedHyperlink);
    CPPUNIT_ASSERT_EQUAL(expectedFragment, rawBookmark(*linkObject));
    const OString expectedHref
        = OString::Concat("xlink:href=\"")
          + OUStringToOString(expectedFragment, RTL_TEXTENCODING_UTF8) + "\"";
    const OString content = readPackageStream(url, u"content.xml"_ustr);
    CPPUNIT_ASSERT_MESSAGE(content.getStr(), content.indexOf(expectedHref) >= 0);

}

// Deleting the target page takes the anchor away. The converted page that links
// to it keeps the link area, but the save must drop the jump that can no longer
// be resolved instead of leaving a stale action in the stored document. The same
// save must keep a bookmark the user created, which does not resolve either: the
// repair is limited to the actions the OFD importer wrote.
CPPUNIT_TEST_FIXTURE(SdrOfdEditTest, testDeletedTargetPageDropsTheLinkAction)
{
    SdDrawDocument& doc = loadOfd(u"ofd/deferred-edit-links.ofd"_ustr);
    auto* shell = doc.GetDocSh();
    auto* controller = sd::GetOfdFastDocument(doc);
    CPPUNIT_ASSERT(controller);
    shell->SetReadOnlyUI(false);
    controller->SetEditMode(true);
    auto* source = doc.GetSdPage(0, PageKind::Standard);
    auto* target = doc.GetSdPage(1, PageKind::Standard);
    SdrView view(doc);
    comphelper::ScopeGuard forget([&] { controller->ForgetView(view); });
    view.ShowSdrPage(source);
    controller->RequestCurrentPage(view);
    waitForReady(*controller, view, *source, std::chrono::seconds(120));
    const LinkAction before = linkAction(*source);
    CPPUNIT_ASSERT_EQUAL(size_t(1), before.Objects);
    CPPUNIT_ASSERT_EQUAL(target, pageWithObject(doc, before.Bookmark));

    // A user shape on the same page with a bookmark that resolves just as little
    // as the imported link after the target page is gone. Its action and target
    // are the user's, not the importer's, so the save must not touch them.
    const OUString userBookmark(u"User bookmark without target"_ustr);
    uno::Reference<drawing::XDrawPagesSupplier> supplier(mxComponent, uno::UNO_QUERY_THROW);
    uno::Reference<beans::XPropertySet> userShape
        = addBookmarkShape(supplier, 0, u"User bookmark shape"_ustr, userBookmark);
    CPPUNIT_ASSERT(userShape.is());
    const size_t sourceObjects = objectCount(*source);

    // Delete the target page while the other pages still show their preview.
    uno::Reference<drawing::XDrawPages> pages = supplier->getDrawPages();
    removePage(*pages, 1);
    CPPUNIT_ASSERT_EQUAL(sal_uInt16(3), doc.GetSdPageCount(PageKind::Standard));
    CPPUNIT_ASSERT(!pageWithObject(doc, before.Bookmark));
    // Until the document is saved the source page still carries the action: the
    // repair is part of the save barrier.
    CPPUNIT_ASSERT_EQUAL(size_t(2), linkAction(*source).Objects);

    utl::TempFileNamed temp;
    temp.EnableKillingFile();
    const OUString url = temp.GetURL();
    uno::Reference<frame::XStorable> storable(mxComponent, uno::UNO_QUERY_THROW);
    shell->SetModified(true);
    storable->storeAsURL(
        url, comphelper::InitPropertySequence(
                 { { "FilterName", uno::Any(OUString::fromUtf8("draw8")) } }));
    CPPUNIT_ASSERT_EQUAL(sal_uInt16(0), controller->GetPendingPageCount());
    // The link area is still there, the jump of the imported link is gone.
    CPPUNIT_ASSERT_EQUAL(sourceObjects, objectCount(*source));
    const LinkAction after = linkAction(*source);
    CPPUNIT_ASSERT_EQUAL(size_t(1), after.Objects);
    CPPUNIT_ASSERT_EQUAL(size_t(1), after.BookmarkActions);
    CPPUNIT_ASSERT_EQUAL(userBookmark, after.Bookmark);

    // The stored document has the same: content of the source page without the
    // imported action, and the user bookmark as a same document link.
    view.HideSdrPage();
    controller->ForgetView(view);
    forget.dismiss();
    loadFromURL(url);
    auto* reloaded = dynamic_cast<SdXImpressDocument*>(mxComponent.get());
    CPPUNIT_ASSERT(reloaded);
    SdDrawDocument& document = *reloaded->GetDocShell()->GetDoc();
    CPPUNIT_ASSERT(!sd::GetOfdFastDocument(document));
    CPPUNIT_ASSERT_EQUAL(sal_uInt16(3), document.GetSdPageCount(PageKind::Standard));
    SdPage* storedSource = document.GetSdPage(0, PageKind::Standard);
    CPPUNIT_ASSERT_EQUAL(sourceObjects, objectCount(*storedSource));
    const LinkAction stored = linkAction(*storedSource);
    CPPUNIT_ASSERT_EQUAL(size_t(1), stored.Objects);
    CPPUNIT_ASSERT_EQUAL(userBookmark, resolvedBookmarkName(stored.Bookmark));
}

// A jump the user re-set on an imported link area is the user's action, even
// when its target page is deleted and the bookmark does not resolve any more:
// the object is still the importer's, but the action no longer is.
CPPUNIT_TEST_FIXTURE(SdrOfdEditTest, testRetargetedImportedLinkKeepsTheUserJump)
{
    SdDrawDocument& doc = loadOfd(u"ofd/deferred-edit-links.ofd"_ustr);
    auto* shell = doc.GetDocSh();
    auto* controller = sd::GetOfdFastDocument(doc);
    CPPUNIT_ASSERT(controller);
    shell->SetReadOnlyUI(false);
    controller->SetEditMode(true);
    auto* source = doc.GetSdPage(0, PageKind::Standard);
    SdrView view(doc);
    comphelper::ScopeGuard forget([&] { controller->ForgetView(view); });
    view.ShowSdrPage(source);
    controller->RequestCurrentPage(view);
    waitForReady(*controller, view, *source, std::chrono::seconds(120));
    const LinkAction imported = linkAction(*source);
    CPPUNIT_ASSERT_EQUAL(size_t(1), imported.BookmarkActions);

    // The user changes the jump of the imported link area to a name of their own.
    const OUString userBookmark(u"User re-targeted bookmark"_ustr);
    SdrObject* linkObject = bookmarkObject(*source);
    CPPUNIT_ASSERT(linkObject);
    uno::Reference<beans::XPropertySet> importedShape(linkObject->getUnoShape(), uno::UNO_QUERY);
    CPPUNIT_ASSERT(importedShape.is());
    importedShape->setPropertyValue(u"Bookmark"_ustr, uno::Any(userBookmark));
    CPPUNIT_ASSERT_EQUAL(userBookmark, linkAction(*source).Bookmark);

    // The imported target page is deleted, so neither bookmark resolves.
    uno::Reference<drawing::XDrawPagesSupplier> supplier(mxComponent, uno::UNO_QUERY_THROW);
    uno::Reference<drawing::XDrawPages> pages = supplier->getDrawPages();
    removePage(*pages, 1);
    CPPUNIT_ASSERT_EQUAL(sal_uInt16(3), doc.GetSdPageCount(PageKind::Standard));
    CPPUNIT_ASSERT(!pageWithObject(doc, imported.Bookmark));

    utl::TempFileNamed temp;
    temp.EnableKillingFile();
    const OUString url = temp.GetURL();
    uno::Reference<frame::XStorable> storable(mxComponent, uno::UNO_QUERY_THROW);
    shell->SetModified(true);
    storable->storeAsURL(
        url, comphelper::InitPropertySequence(
                 { { "FilterName", uno::Any(OUString::fromUtf8("draw8")) } }));
    CPPUNIT_ASSERT_EQUAL(sal_uInt16(0), controller->GetPendingPageCount());
    // The re-set jump survived the save barrier.
    const LinkAction kept = linkAction(*source);
    CPPUNIT_ASSERT_EQUAL(size_t(1), kept.Objects);
    CPPUNIT_ASSERT_EQUAL(size_t(1), kept.BookmarkActions);
    CPPUNIT_ASSERT_EQUAL(userBookmark, kept.Bookmark);

    view.HideSdrPage();
    controller->ForgetView(view);
    forget.dismiss();
    loadFromURL(url);
    auto* reloaded = dynamic_cast<SdXImpressDocument*>(mxComponent.get());
    CPPUNIT_ASSERT(reloaded);
    SdDrawDocument& document = *reloaded->GetDocShell()->GetDoc();
    CPPUNIT_ASSERT_EQUAL(sal_uInt16(3), document.GetSdPageCount(PageKind::Standard));
    const LinkAction stored = linkAction(*document.GetSdPage(0, PageKind::Standard));
    CPPUNIT_ASSERT_EQUAL(size_t(1), stored.Objects);
    CPPUNIT_ASSERT_EQUAL(userBookmark, resolvedBookmarkName(stored.Bookmark));
}

// A copy of the target page must not become the new jump target when the
// original is deleted: the copy never inherited the anchor, so the link has no
// destination any more and the save drops the action.
CPPUNIT_TEST_FIXTURE(SdrOfdEditTest, testDeletedTargetPageWithACopyDropsTheLinkAction)
{
    SdDrawDocument& doc = loadOfd(u"ofd/deferred-edit-links.ofd"_ustr);
    auto* shell = doc.GetDocSh();
    auto* controller = sd::GetOfdFastDocument(doc);
    CPPUNIT_ASSERT(controller);
    shell->SetReadOnlyUI(false);
    controller->SetEditMode(true);
    auto* source = doc.GetSdPage(0, PageKind::Standard);
    auto* target = doc.GetSdPage(1, PageKind::Standard);
    SdrView view(doc);
    comphelper::ScopeGuard forget([&] { controller->ForgetView(view); });
    view.ShowSdrPage(source);
    controller->RequestCurrentPage(view);
    waitForReady(*controller, view, *source, std::chrono::seconds(120));
    const LinkAction before = linkAction(*source);
    CPPUNIT_ASSERT_EQUAL(size_t(1), before.BookmarkActions);
    CPPUNIT_ASSERT_EQUAL(target, pageWithObject(doc, before.Bookmark));

    // Duplicate the target page, put the copy in front of it and delete the
    // original: the copy sits exactly where the anchor used to be found.
    uno::Reference<drawing::XDrawPageDuplicator> duplicator(mxComponent, uno::UNO_QUERY_THROW);
    uno::Reference<drawing::XDrawPagesSupplier> supplier(mxComponent, uno::UNO_QUERY_THROW);
    uno::Reference<drawing::XDrawPage> page;
    CPPUNIT_ASSERT(supplier->getDrawPages()->getByIndex(1) >>= page);
    CPPUNIT_ASSERT(duplicator->duplicate(page).is());
    SdPage* copy = doc.GetSdPage(2, PageKind::Standard);
    moveStandardPage(doc, 2, 1);
    CPPUNIT_ASSERT_EQUAL(copy, doc.GetSdPage(1, PageKind::Standard));
    CPPUNIT_ASSERT_EQUAL(target, doc.GetSdPage(2, PageKind::Standard));
    uno::Reference<drawing::XDrawPages> pages = supplier->getDrawPages();
    removePage(*pages, 2);
    CPPUNIT_ASSERT_EQUAL(sal_uInt16(4), doc.GetSdPageCount(PageKind::Standard));
    CPPUNIT_ASSERT_EQUAL(copy, doc.GetSdPage(1, PageKind::Standard));
    // The bookmark has no target any more, neither on the copy nor elsewhere.
    CPPUNIT_ASSERT(!pageWithObject(doc, before.Bookmark));
    CPPUNIT_ASSERT_EQUAL(sal_uInt16(0), anchorCount(*copy));

    utl::TempFileNamed temp;
    temp.EnableKillingFile();
    const OUString url = temp.GetURL();
    uno::Reference<frame::XStorable> storable(mxComponent, uno::UNO_QUERY_THROW);
    shell->SetModified(true);
    storable->storeAsURL(
        url, comphelper::InitPropertySequence(
                 { { "FilterName", uno::Any(OUString::fromUtf8("draw8")) } }));
    CPPUNIT_ASSERT_EQUAL(sal_uInt16(0), controller->GetPendingPageCount());
    CPPUNIT_ASSERT_EQUAL(size_t(0), linkAction(*source).Objects);
    CPPUNIT_ASSERT_EQUAL(sal_uInt16(0), anchorCount(*copy));

    view.HideSdrPage();
    controller->ForgetView(view);
    forget.dismiss();
    loadFromURL(url);
    auto* reloaded = dynamic_cast<SdXImpressDocument*>(mxComponent.get());
    CPPUNIT_ASSERT(reloaded);
    SdDrawDocument& document = *reloaded->GetDocShell()->GetDoc();
    CPPUNIT_ASSERT_EQUAL(sal_uInt16(4), document.GetSdPageCount(PageKind::Standard));
    CPPUNIT_ASSERT_EQUAL(size_t(0),
                         linkAction(*document.GetSdPage(0, PageKind::Standard)).Objects);
    CPPUNIT_ASSERT_EQUAL(sal_uInt16(0), anchorCount(*document.GetSdPage(1, PageKind::Standard)));
}

// A document with an outline writes the navigator property when it is stored.
// Saving the same session again used to fail because the property already
// existed; it must update it instead, without stacking new anchors.
CPPUNIT_TEST_FIXTURE(SdrOfdEditTest, testNavigationSurvivesRepeatedSave)
{
    SdDrawDocument& doc = loadOfd(u"ofd/deferred-edit-nav.ofd"_ustr);
    auto* shell = doc.GetDocSh();
    auto* controller = sd::GetOfdFastDocument(doc);
    CPPUNIT_ASSERT(controller);
    CPPUNIT_ASSERT_EQUAL(sal_uInt16(4), doc.GetSdPageCount(PageKind::Standard));
    // The reader keeps the outline in the source file until the session is saved.
    CPPUNIT_ASSERT(!hasNavigation(doc));
    // Saving again (store) after the first save requires edit mode: the reader
    // leaves the document UI read only, exactly like for the user pressing Edit.
    shell->SetReadOnlyUI(false);
    controller->SetEditMode(true);

    utl::TempFileNamed temp;
    temp.EnableKillingFile();
    const OUString url = temp.GetURL();
    uno::Reference<frame::XStorable> storable(mxComponent, uno::UNO_QUERY_THROW);
    storable->storeAsURL(
        url, comphelper::InitPropertySequence(
                 { { "FilterName", uno::Any(OUString::fromUtf8("draw8")) } }));
    CPPUNIT_ASSERT_EQUAL(sal_uInt16(0), controller->GetPendingPageCount());
    CPPUNIT_ASSERT(hasNavigation(doc));
    const std::vector<NavigationEntry> entries = readNavigation(doc);
    CPPUNIT_ASSERT_EQUAL(size_t(4), entries.size());
    CPPUNIT_ASSERT_EQUAL(u"Cover"_ustr, entries[0].Title);
    CPPUNIT_ASSERT_EQUAL(0u, entries[0].Depth);
    CPPUNIT_ASSERT_EQUAL(u"Chapter 1"_ustr, entries[1].Title);
    CPPUNIT_ASSERT_EQUAL(u"Section 1.1"_ustr, entries[2].Title);
    CPPUNIT_ASSERT_EQUAL(1u, entries[2].Depth);
    SdPage* page1 = doc.GetSdPage(0, PageKind::Standard);
    SdPage* page2 = doc.GetSdPage(1, PageKind::Standard);
    SdPage* page3 = doc.GetSdPage(2, PageKind::Standard);
    SdPage* page4 = doc.GetSdPage(3, PageKind::Standard);
    CPPUNIT_ASSERT_EQUAL(page1, pageWithObject(doc, entries[0].Target));
    CPPUNIT_ASSERT_EQUAL(page2, pageWithObject(doc, entries[1].Target));
    CPPUNIT_ASSERT_EQUAL(page3, pageWithObject(doc, entries[2].Target));
    CPPUNIT_ASSERT_EQUAL(page4, pageWithObject(doc, entries[3].Target));
    const sal_uInt16 anchors
        = anchorCount(*page1) + anchorCount(*page2) + anchorCount(*page3) + anchorCount(*page4);
    CPPUNIT_ASSERT_EQUAL(sal_uInt16(4), anchors);

    // Second save of the same session, after moving a page and editing another.
    for (sal_uInt16 index = 0; index < 4; ++index)
        doc.GetSdPage(index, PageKind::Standard)
            ->GetObj(0)
            ->SetTitle(u"OFD nav page "_ustr + OUString::number(index + 1));
    moveStandardPage(doc, 3, 0);
    page1->GetObj(1)->SetTitle(u"OFD navigation edit"_ustr);
    shell->SetModified(true);
    storable->store();

    // The property is the same, no anchor was added twice, and every target still
    // lives on the page of the OFD page it was written for.
    const std::vector<NavigationEntry> again = readNavigation(doc);
    CPPUNIT_ASSERT_EQUAL(entries.size(), again.size());
    for (size_t index = 0; index < entries.size(); ++index)
    {
        CPPUNIT_ASSERT_EQUAL(entries[index].Title, again[index].Title);
        CPPUNIT_ASSERT_EQUAL(entries[index].Depth, again[index].Depth);
        CPPUNIT_ASSERT_EQUAL(entries[index].Target, again[index].Target);
    }
    CPPUNIT_ASSERT_EQUAL(anchors, sal_uInt16(anchorCount(*page1) + anchorCount(*page2)
                                             + anchorCount(*page3) + anchorCount(*page4)));
    CPPUNIT_ASSERT_EQUAL(page1, pageWithObject(doc, again[0].Target));
    CPPUNIT_ASSERT_EQUAL(page2, pageWithObject(doc, again[1].Target));
    CPPUNIT_ASSERT_EQUAL(page3, pageWithObject(doc, again[2].Target));
    CPPUNIT_ASSERT_EQUAL(page4, pageWithObject(doc, again[3].Target));
    CPPUNIT_ASSERT(!shell->IsModified());

    // The stored file keeps the page order, the edit and a working outline.
    loadFromURL(url);
    auto* reloaded = dynamic_cast<SdXImpressDocument*>(mxComponent.get());
    CPPUNIT_ASSERT(reloaded);
    SdDrawDocument& document = *reloaded->GetDocShell()->GetDoc();
    CPPUNIT_ASSERT(!sd::GetOfdFastDocument(document));
    CPPUNIT_ASSERT_EQUAL(sal_uInt16(4), document.GetSdPageCount(PageKind::Standard));
    const std::vector<NavigationEntry> stored = readNavigation(document);
    CPPUNIT_ASSERT_EQUAL(size_t(4), stored.size());
    CPPUNIT_ASSERT_EQUAL(u"Cover"_ustr, stored[0].Title);
    CPPUNIT_ASSERT_EQUAL(u"Section 1.1"_ustr, stored[2].Title);
    CPPUNIT_ASSERT_EQUAL(u"Appendix"_ustr, stored[3].Title);
    const auto titleOf = [](SdPage* page) { return page->GetObj(0)->GetTitle(); };
    SdPage* cover = pageWithObject(document, stored[0].Target);
    SdPage* appendix = pageWithObject(document, stored[3].Target);
    CPPUNIT_ASSERT(cover);
    CPPUNIT_ASSERT(appendix);
    CPPUNIT_ASSERT_EQUAL(u"OFD nav page 1"_ustr, titleOf(cover));
    CPPUNIT_ASSERT_EQUAL(u"OFD nav page 4"_ustr, titleOf(appendix));
    // The moved page is the first one now, and the outline target moved with it.
    CPPUNIT_ASSERT_EQUAL(document.GetSdPage(0, PageKind::Standard), appendix);
    bool edited = false;
    for (sal_uInt32 index = 0; index < cover->GetObjCount(); ++index)
        if (cover->GetObj(index)->GetTitle() == u"OFD navigation edit"_ustr)
            edited = true;
    CPPUNIT_ASSERT(edited);
}

// The save barrier must keep the rollback and retry behaviour of a single page
// conversion: a failure leaves the session untouched and saving again finishes it.
CPPUNIT_TEST_FIXTURE(SdrOfdEditTest, testSaveBarrierRollsBackAndRetries)
{
    SdDrawDocument& doc = loadOfd(u"ofd/deferred-edit-nav.ofd"_ustr);
    auto* shell = doc.GetDocSh();
    auto* controller = sd::GetOfdFastDocument(doc);
    CPPUNIT_ASSERT(controller);
    CPPUNIT_ASSERT_EQUAL(sal_uInt16(4), controller->GetPendingPageCount());

    // Page 3 fails after its objects and metadata were swapped in.
    controller->FailNextConversionForTest(2);
    CPPUNIT_ASSERT(!controller->PrepareForSave());
    CPPUNIT_ASSERT_EQUAL(sal_uInt16(2), controller->GetPendingPageCount());
    CPPUNIT_ASSERT(objectCount(*doc.GetSdPage(0, PageKind::Standard)) > 1);
    CPPUNIT_ASSERT(objectCount(*doc.GetSdPage(1, PageKind::Standard)) > 1);
    // The failed page is back to its reader preview, the page behind it was not
    // converted, and no document property was written.
    CPPUNIT_ASSERT_EQUAL(size_t(1), objectCount(*doc.GetSdPage(2, PageKind::Standard)));
    CPPUNIT_ASSERT_EQUAL(size_t(1), objectCount(*doc.GetSdPage(3, PageKind::Standard)));
    CPPUNIT_ASSERT(!hasNavigation(doc));
    CPPUNIT_ASSERT(!shell->IsModified());

    // Saving again is the retry entry point and finishes the session.
    CPPUNIT_ASSERT(controller->PrepareForSave());
    CPPUNIT_ASSERT_EQUAL(sal_uInt16(0), controller->GetPendingPageCount());
    CPPUNIT_ASSERT(hasNavigation(doc));
    std::vector<PageSignature> signatures;
    for (sal_uInt16 index = 0; index < 4; ++index)
        signatures.push_back(pageSignature(*doc.GetSdPage(index, PageKind::Standard)));
    // A fully converted session is stored as it is: the second save does not
    // convert or rewrite any page.
    CPPUNIT_ASSERT(controller->PrepareForSave());
    for (sal_uInt16 index = 0; index < 4; ++index)
        CPPUNIT_ASSERT_EQUAL(signatures[index],
                             pageSignature(*doc.GetSdPage(index, PageKind::Standard)));
}

// Exporting a session whose pages were added, deleted or reordered still
// materializes the remaining previews: saving and exporting share the same page
// conversion, so the page count no longer has to match the import here either.
CPPUNIT_TEST_FIXTURE(SdrOfdEditTest, testExportAfterPageStructureChanges)
{
    SdDrawDocument& doc = loadOfd(u"ofd/deferred-edit-nav.ofd"_ustr);
    auto* shell = doc.GetDocSh();
    auto* controller = sd::GetOfdFastDocument(doc);
    CPPUNIT_ASSERT(controller);
    SdrView view(doc);
    auto* first = doc.GetSdPage(0, PageKind::Standard);
    view.ShowSdrPage(first);
    shell->SetReadOnlyUI(false);
    controller->SetEditMode(true);
    controller->RequestCurrentPage(view);
    waitForReady(*controller, view, *first, std::chrono::seconds(120));
    CPPUNIT_ASSERT_EQUAL(sal_uInt16(3), controller->GetPendingPageCount());

    // Delete the last page and add a page behind the first one, while the other
    // pages still show their preview: [page1, page2, page3, page4] ->
    // [page1, page2, page3] -> [page1, new, page2, page3].
    uno::Reference<drawing::XDrawPagesSupplier> supplier(mxComponent, uno::UNO_QUERY_THROW);
    uno::Reference<drawing::XDrawPages> pages = supplier->getDrawPages();
    removePage(*pages, 3);
    insertPageWithMarker(supplier, 0, u"Export page marker"_ustr);
    CPPUNIT_ASSERT_EQUAL(sal_uInt16(4), doc.GetSdPageCount(PageKind::Standard));

    uno::Reference<view::XRenderable> renderable(mxComponent, uno::UNO_QUERY_THROW);
    uno::Any selection;
    selection <<= mxComponent;
    const uno::Sequence<beans::PropertyValue> options{
        comphelper::makePropertyValue(u"MaterializeDeferredPages"_ustr, true),
        comphelper::makePropertyValue(u"PerPageSize"_ustr, true)
    };
    CPPUNIT_ASSERT_EQUAL(sal_Int32(4), renderable->getRendererCount(selection, options));
    CPPUNIT_ASSERT_EQUAL(sal_uInt16(0), controller->GetPendingPageCount());
    CPPUNIT_ASSERT(objectCount(*doc.GetSdPage(0, PageKind::Standard)) > 1);
    CPPUNIT_ASSERT_EQUAL(size_t(1), objectCount(*doc.GetSdPage(1, PageKind::Standard)));
    CPPUNIT_ASSERT(objectCount(*doc.GetSdPage(2, PageKind::Standard)) > 1);
    CPPUNIT_ASSERT(objectCount(*doc.GetSdPage(3, PageKind::Standard)) > 1);
    view.HideSdrPage();
    controller->ForgetView(view);
}

// A run whose glyphs are turned away from the run axis cannot be one Draw text
// object: a Draw text object turns all of its characters at once. The editable
// import therefore uses one shape per character, and a lone glyph - the
// punctuation and the CJK characters Foxit writes as separate objects of a
// rotated line - must be turned by rotating its single shape. Its shape used to
// follow the run direction, which is page horizontal for these runs, so the
// glyph stayed upright.
CPPUNIT_TEST_FIXTURE(SdrOfdEditTest, testRotatedTextKeepsTheGlyphAngle)
{
    SdDrawDocument& doc = loadOfd(u"ofd/rotated-text.ofd"_ustr);
    auto* shell = doc.GetDocSh();
    CPPUNIT_ASSERT(shell);
    auto* controller = sd::GetOfdFastDocument(doc);
    CPPUNIT_ASSERT(controller);
    SdrPage* page = doc.GetSdPage(0, PageKind::Standard);
    CPPUNIT_ASSERT(page);
    SdrView view(doc);
    comphelper::ScopeGuard forget([&] { controller->ForgetView(view); });
    view.ShowSdrPage(page);
    // Reading mode is only UI read-only; the edit command clears it and the
    // current page is converted on demand.
    shell->SetReadOnlyUI(true);
    controller->SetEditMode(false);
    controller->RequestCurrentPage(view);
    shell->SetReadOnlyUI(false);
    controller->SetEditMode(true);
    controller->RequestCurrentPage(view);
    waitForReady(*controller, view, *page, std::chrono::seconds(120));

    std::vector<sal_Int32> angles;
    bool sawBold = false;
    bool sawItalic = false;
    for (sal_uInt32 index = 0; index < page->GetObjCount(); ++index)
    {
        auto* text = dynamic_cast<SdrTextObj*>(page->GetObj(index));
        if (!text)
            continue;
        uno::Reference<text::XText> xText(text->getUnoShape(), uno::UNO_QUERY);
        const OUString content = xText.is() ? xText->getString() : OUString();
        // The weight and the oblique matrix of the sample must survive as
        // character weight and posture; dropping the OFD flags made the bold
        // run regular and the italic run upright.
        if (content == u"粗")
        {
            assertOfdCharStyle(*text, 150.0f, awt::FontSlant_NONE);
            sawBold = true;
            continue;
        }
        if (content == u"斜")
        {
            assertOfdCharStyle(*text, 100.0f, awt::FontSlant_ITALIC);
            sawItalic = true;
            continue;
        }
        // Only the magnitude is checked: the sign just says which way Draw
        // counts a positive shape rotation, and the stored angle is normalized
        // to [0, 360) so a turn in the other direction shows up as 270 degrees.
        sal_Int32 angle = text->GetRotateAngle().get() % 36000;
        if (angle < 0)
            angle += 36000;
        angles.push_back(std::min(angle, 36000 - angle));
    }
    CPPUNIT_ASSERT_MESSAGE("bold OFD text was converted", sawBold);
    CPPUNIT_ASSERT_MESSAGE("italic OFD text was converted", sawItalic);
    std::sort(angles.begin(), angles.end());
    // "AB" stays upright. The single "，" and "行" of a rotated line, the single
    // "唐" turned by CharDirection="90", and both glyphs of "带圈" are turned 90
    // degrees, which is the glyph angle of the sample (CTM = rotate(-90)).
    const std::vector<sal_Int32> expected{ 0, 9000, 9000, 9000, 9000, 9000 };
    CPPUNIT_ASSERT_EQUAL(expected.size(), angles.size());
    for (size_t index = 0; index < expected.size(); ++index)
        CPPUNIT_ASSERT_EQUAL(expected[index], angles[index]);
}

CPPUNIT_PLUGIN_IMPLEMENT();
