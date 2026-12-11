/* This file is part of the LibreOffice project.
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/. */

#include "ofdexport.hxx"

#include "metafilemapper.hxx"
#include "ofdnavigation.hxx"

#include <filter/ofd/OfdPackage.hxx>

#include <com/sun/star/awt/Size.hpp>
#include <com/sun/star/awt/XDevice.hpp>
#include <com/sun/star/beans/PropertyValue.hpp>
#include <com/sun/star/document/XDocumentProperties.hpp>
#include <com/sun/star/document/XDocumentPropertiesSupplier.hpp>
#include <com/sun/star/drawing/XShapes.hpp>
#include <com/sun/star/frame/XController.hpp>
#include <com/sun/star/io/XOutputStream.hpp>
#include <com/sun/star/lang/XServiceInfo.hpp>
#include <com/sun/star/view/XRenderable.hpp>

#include <comphelper/propertysequence.hxx>
#include <comphelper/propertyvalue.hxx>
#include <comphelper/scopeguard.hxx>
#include <comphelper/sequence.hxx>
#include <cppuhelper/supportsservice.hxx>
#include <osl/file.hxx>
#include <sal/log.hxx>
#include <tools/multisel.hxx>
#include <tools/stream.hxx>
#include <unotools/tempfile.hxx>
#include <vcl/gdimtf.hxx>
#include <vcl/pdfextoutdevdata.hxx>
#include <vcl/svapp.hxx>
#include <vcl/virdev.hxx>
#include <toolkit/awt/vclxdevice.hxx>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <memory>
#include <vector>

#include <boost/property_tree/json_parser/error.hpp>

using namespace css;

namespace filter::ofd
{
namespace
{
OUString constServiceName = u"com.sun.star.document.OFDFilter"_ustr;

/// The export phases are also written to stderr when LO_OFD_DEBUG is set; the
/// sal log framework is not available in every build.
bool debugEnabled()
{
    static const bool s_enabled = std::getenv("LO_OFD_DEBUG") != nullptr;
    return s_enabled;
}

void debugLog(const OUString& rMessage)
{
    if (!debugEnabled())
        return;
    const OString aLine = OUStringToOString(rMessage, RTL_TEXTENCODING_UTF8);
    std::fwrite(aLine.getStr(), 1, aLine.getLength(), stderr);
    std::fputc('\n', stderr);
    std::fflush(stderr);
}

/// Reads a file completely; returns false when it is not readable.
bool readFile(const OUString& rURL, std::vector<sal_uInt8>& rContent)
{
    SvFileStream aStream(rURL, StreamMode::READ);
    if (!aStream.IsOpen())
        return false;
    rContent.resize(aStream.remainingSize());
    if (!rContent.empty() && aStream.ReadBytes(rContent.data(), rContent.size()) != rContent.size())
        return false;
    return true;
}

/** Message of an exception of any type, so that every failure can be reported
    with its original error text. */
OUString errorText(const uno::Exception& rError)
{
    return rError.Message.isEmpty() ? u"unspecified UNO exception"_ustr : rError.Message;
}

/** Replaces the value of an already present rendering option. */
void setOptionValue(uno::Sequence<beans::PropertyValue>& rOptions, const OUString& rName,
                    const uno::Any& rValue)
{
    auto* pOptions = rOptions.getArray();
    for (sal_Int32 i = 0; i < rOptions.getLength(); ++i)
    {
        if (pOptions[i].Name == rName)
        {
            pOptions[i].Value = rValue;
            return;
        }
    }
}

/** Copies a print option of the caller into the render options.

    Calc reads the print content, the page range, the even/odd choice and the
    "one page per sheet" mode from the render options of XRenderable
    (ScModelObj::FillRenderMarkData() and ScModelObj::getRendererCount()).  The
    PDF export passes the two options its dialog offers (PageRange and
    SinglePageSheets) and leaves the rest to the print dialog, which hands the
    same values over as job options.

    An option is only forwarded when the caller supplied it with the type the
    module expects, so an export without these FilterData values renders
    exactly like before and like the PDF export.

    @return whether the value reached the render options, that is whether the
            caller supplied the option with the expected type.  A caller that
            has to derive another option from this one (PrintRange from
            PageRange) must not look at the name alone: a value of the wrong
            type is dropped here and the module never sees it. */
template <typename T>
bool forwardOption(const std::vector<beans::PropertyValue>& rArguments, std::u16string_view rName,
                   std::vector<beans::PropertyValue>& rOptions)
{
    for (const auto& rValue : rArguments)
    {
        if (rValue.Name != rName)
            continue;
        T aValue{};
        if (rValue.Value >>= aValue)
        {
            rOptions.push_back(comphelper::makePropertyValue(rValue.Name, aValue));
            debugLog(u"ofd-export: forwarding option "_ustr + rValue.Name);
            return true;
        }
        SAL_WARN("filter.ofd", "OFD export: ignoring " << rValue.Name
                                            << " of an unexpected type");
        return false;
    }
    return false;
}

/** Whether the document of a reference supports a service. */
bool supportsService(const uno::Reference<lang::XComponent>& rDocument, std::u16string_view rService)
{
    const uno::Reference<lang::XServiceInfo> xInfo(rDocument, uno::UNO_QUERY);
    if (!xInfo.is())
        return false;
    try
    {
        return xInfo->supportsService(OUString(rService));
    }
    catch (const uno::Exception&)
    {
        return false;
    }
}

/** Whether a document paginates presenter notes pages.

    The notes pages are a second set of pages of a presentation: the PDF export
    offers them ("Export notes pages" / "Export only notes pages") for a
    presentation and asks the renderer for them with the same option.  A
    document of another module has no notes pages and ignores the option, so it
    must not be asked for a second pass of the pages it already rendered. */
bool hasNotesPages(const uno::Reference<lang::XComponent>& rDocument)
{
    return supportsService(rDocument, u"com.sun.star.presentation.PresentationDocument");
}

/** Whether a module selects the pages of a page range while it paginates.

    A spreadsheet reads the print options (PrintContent, PageRange, ...) while it
    paginates (ScModelObj::FillRenderMarkData()), so its renderer count is already
    the page set the caller asked for.  A text document paginates every page of the
    document, even for the PDF export, which walks the page range itself and asks
    for the pages inside it; the navigation data of a text document is recorded
    with the page numbers of that walk (see appendPdfExportNavigation()), so the
    export has to select the same pages to keep the two consistent. */
bool appliesPageRangeWhilePaging(const uno::Reference<lang::XComponent>& rDocument)
{
    return !supportsService(rDocument, u"com.sun.star.text.TextDocument");
}

/** The renderers of a pass, in the order they are exported.

    Without a page range, or for a module that applies the range itself, every
    renderer of the pagination is rendered.  A text document keeps its whole
    pagination, so the pages the caller named are selected here.  The numbers of
    the range are the numbers a user enters ("2" is the second page of the
    document), the same convention the PDF export uses for the same option and the
    one SwEnhancedPDFExportHelper numbers the recorded pages with. */
std::vector<sal_Int32> renderersToRender(sal_Int32 nRendererCount,
                                         const std::vector<beans::PropertyValue>& rArguments,
                                         bool bApplyPageRange)
{
    std::vector<sal_Int32> aRenderers;
    if (nRendererCount <= 0)
        return aRenderers;
    aRenderers.reserve(size_t(nRendererCount));
    for (sal_Int32 nRenderer = 0; nRenderer < nRendererCount; ++nRenderer)
        aRenderers.push_back(nRenderer);
    if (!bApplyPageRange)
        return aRenderers;

    // A page range whose value is not a text has already been dropped from the
    // render options by forwardOption(). An absent or empty range means all
    // renderers, matching the export default.
    OUString aPageRange;
    for (const auto& rValue : rArguments)
    {
        if (rValue.Name != "PageRange")
            continue;
        rValue.Value >>= aPageRange;
        break;
    }
    if (aPageRange.isEmpty())
        return aRenderers;

    aRenderers.clear();
    // PageRange uses the user-facing, one-based page numbers. Renderer indexes
    // are zero-based, so pass the logical offset explicitly to avoid selecting
    // the page after every requested page.
    const StringRangeEnumerator aRange(aPageRange, 0, nRendererCount - 1, -1);
    for (auto it = aRange.begin(); it != aRange.end(); ++it)
        aRenderers.push_back(*it);
    return aRenderers;
}

/// Product name of the export; it is not the author of the document.
constexpr std::u16string_view constCreator = u"LoongOffice";

/** Copies the metadata of the document into the package.

    OFD.xml carries a DocInfo, so the title, the author, the subject and the
    keywords of the document are exported the way the PDF export fills its
    document information.  A property without a value is not written at all, and
    a document that does not expose its properties still exports: metadata never
    decides whether an export succeeds. */
void applyDocumentProperties(const uno::Reference<lang::XComponent>& rDocument,
                             Package& rPackage)
{
    rPackage.setCreator(OUString(constCreator));
    try
    {
        uno::Reference<document::XDocumentPropertiesSupplier> xSupplier(rDocument, uno::UNO_QUERY);
        if (!xSupplier.is())
            return;
        uno::Reference<document::XDocumentProperties> xProperties
            = xSupplier->getDocumentProperties();
        if (!xProperties.is())
            return;
        const OUString aTitle = xProperties->getTitle();
        const OUString aAuthor = xProperties->getAuthor();
        rPackage.setTitle(aTitle);
        rPackage.setAuthor(aAuthor);
        rPackage.setSubject(xProperties->getSubject());
        // The standard keeps the keywords as a list of Keyword nodes, so every
        // keyword of the document is forwarded as its own entry.  Joining them
        // into one comma separated text (as the PDF export does) would make a
        // keyword that contains a comma indistinguishable from two keywords.
        const uno::Sequence<OUString> aKeywords = xProperties->getKeywords();
        std::vector<OUString> aKeywordList;
        aKeywordList.reserve(aKeywords.getLength());
        for (const OUString& rKeyword : aKeywords)
            aKeywordList.push_back(rKeyword);
        rPackage.setKeywords(std::move(aKeywordList));
        debugLog(u"ofd-export: title=\""_ustr + aTitle + u"\", author=\""_ustr + aAuthor
                 + u"\""_ustr);
    }
    catch (const uno::Exception& rError)
    {
        // A document without usable property access must still export.
        SAL_WARN("filter.ofd", "Unable to read the document properties: " << errorText(rError));
        debugLog(u"ofd-export: exporting without document metadata: "_ustr + errorText(rError));
    }
    catch (...)
    {
        debugLog(u"ofd-export: exporting without document metadata: unknown error"_ustr);
    }
}

/** Copies the outline and the link areas of the document into the package.

    A module that exposes its pages without a layout (a presentation, a drawing)
    is read through its own interfaces, see collectNavigation().  Modules that
    only know where a heading or a link ends up while they lay the page out
    record it for the PDF export instead (PDFExtOutDevData on the render
    device), and that recording is the second source of the navigation data, see
    appendPdfExportNavigation().  A document without navigation data simply
    exports without an outline or link annotations.

    rRendererPages maps a renderer index to the page of the package and is the
    numbering the pages of a module have that exposes them through its own
    interfaces; rRecordedPages maps the page numbers the renderer recorded to the
    page of the package, which are the positions in the page set of the output.
    rSelection is the selection of the export: a set of shapes is written as the
    first page of the package alone, so only the links of those shapes belong to
    that page. */
void applyNavigation(const uno::Reference<lang::XComponent>& rDocument,
                     const uno::Any& rSelection, const std::vector<sal_Int32>& rRendererPages,
                     const std::vector<sal_Int32>& rRecordedPages,
                     const vcl::PDFExtOutDevData* pPdfData, Package& rPackage)
{
    try
    {
        Navigation aNavigation = collectNavigation(rDocument, rSelection, rRendererPages);
        if (pPdfData)
        {
            // Only a text document records a heading tree for its outline; the
            // page lists of a presentation and of a spreadsheet come from the
            // pages themselves and do not belong into it.
            const bool bTakeOutline
                = supportsService(rDocument, u"com.sun.star.text.TextDocument");
            appendPdfExportNavigation(*pPdfData, rRecordedPages, aNavigation, bTakeOutline);
        }
        if (aNavigation.empty())
            return;
        sal_Int32 nLinks = 0;
        for (const auto& [nPage, rLinks] : aNavigation.links)
        {
            for (const auto& rLink : rLinks)
            {
                rPackage.addLink(nPage, rLink);
                ++nLinks;
            }
        }
        rPackage.setOutlines(std::move(aNavigation.outlines));
        debugLog(u"ofd-export: "_ustr + OUString::number(rPackage.getOutlineCount())
                 + u" outline entr(y/ies), "_ustr + OUString::number(nLinks)
                 + u" link(s)"_ustr);
    }
    catch (const uno::Exception& rError)
    {
        // Navigation is an addition to the pages, never a reason to fail an
        // export that could write every page.
        SAL_WARN("filter.ofd", "Unable to read the navigation data: " << errorText(rError));
        debugLog(u"ofd-export: exporting without navigation data: "_ustr
                 + errorText(rError));
    }
    catch (...)
    {
        debugLog(u"ofd-export: exporting without navigation data: unknown error"_ustr);
    }
}

void reportStreamError(const OUString& rReason)
{
    SAL_WARN("filter.ofd", "Unable to deliver the OFD package: " << rReason);
    debugLog(u"ofd-export: writing the package failed: "_ustr + rReason);
}

/** Hands the complete package to the stream of the caller.

    The stream is owned by the caller and cannot be rolled back: when
    writeBytes() has returned and a later call fails, the stream may already
    hold the complete package, and a caller that cannot discard the stream has
    to throw the output away.  Nothing is written before the package exists, so
    a stream never receives data for a render, cancel or packaging failure. */
bool writeStream(const uno::Reference<io::XOutputStream>& rStream,
                 const std::vector<sal_uInt8>& rContent)
{
    if (!rStream.is())
        return false;
    try
    {
        rStream->writeBytes(uno::Sequence<sal_Int8>(
            reinterpret_cast<const sal_Int8*>(rContent.data()), rContent.size()));
        rStream->flush();
        rStream->closeOutput();
        return true;
    }
    catch (const uno::Exception& rError)
    {
        reportStreamError(errorText(rError));
    }
    catch (const std::exception& rError)
    {
        reportStreamError(OUString::createFromAscii(rError.what()));
    }
    catch (...)
    {
        reportStreamError(u"unknown error while writing the output stream"_ustr);
    }
    debugLog(u"ofd-export: the output stream may already hold data, "
             u"the caller has to discard it"_ustr);
    return false;
}

}

ExportFilter::ExportFilter(uno::Reference<uno::XComponentContext> xContext)
    : mxContext(std::move(xContext))
{
}

ExportFilter::~ExportFilter() = default;

OUString SAL_CALL ExportFilter::getImplementationName()
{
    return u"com.sun.star.comp.filter.OFDFilter"_ustr;
}

sal_Bool SAL_CALL ExportFilter::supportsService(const OUString& rServiceName)
{
    return cppu::supportsService(this, rServiceName);
}

uno::Sequence<OUString> SAL_CALL ExportFilter::getSupportedServiceNames()
{
    return { constServiceName };
}

void SAL_CALL ExportFilter::setSourceDocument(const uno::Reference<lang::XComponent>& xDocument)
{
    mxDocument = xDocument;
}

void SAL_CALL ExportFilter::cancel() { mbCancelled = true; }

void SAL_CALL ExportFilter::initialize(const uno::Sequence<uno::Any>&) {}

bool ExportFilter::fail(std::u16string_view rStage, sal_Int32 nPage, const OUString& rMessage)
{
    maFailureStage = OUString(rStage);
    mnFailurePage = nPage;
    maFailureMessage = rMessage;
    SAL_WARN("filter.ofd", "OFD export failed in stage " << maFailureStage << ", page " << nPage
                                                        << ": " << rMessage);
    debugLog(u"ofd-export: failed, stage="_ustr + maFailureStage + u", page="_ustr
             + OUString::number(nPage) + u", error="_ustr + rMessage);
    return false;
}

sal_Bool SAL_CALL ExportFilter::filter(const uno::Sequence<beans::PropertyValue>& rDescriptor)
{
    SolarMutexGuard aGuard;
    debugLog(u"ofd-export: start, "_ustr + OUString::number(rDescriptor.getLength())
             + u" argument(s)"_ustr);
    const bool bResult = exportDocument(rDescriptor);
    debugLog(u"ofd-export: finished: "_ustr + (bResult ? u"success"_ustr : u"failure"_ustr));
    return bResult;
}

/** Filter arguments, flattened.

    A caller of XStorable::storeToURL() passes its FilterData as one argument
    named "FilterData", while the command line hands the same values over as
    individual arguments.  Both describe the same options, so they are collected
    into one sequence. */
void collectArguments(const uno::Sequence<beans::PropertyValue>& rDescriptor,
                      std::vector<beans::PropertyValue>& rArguments)
{
    for (const auto& rValue : rDescriptor)
    {
        if (rValue.Name == "FilterData")
        {
            uno::Sequence<beans::PropertyValue> aNested;
            if (rValue.Value >>= aNested)
            {
                collectArguments(aNested, rArguments);
                continue;
            }
            // Scripting languages pass the sequence without its element type.
            uno::Sequence<uno::Any> aUntyped;
            if (rValue.Value >>= aUntyped)
            {
                bool bConverted = true;
                std::vector<beans::PropertyValue> aValues;
                for (const auto& rEntry : aUntyped)
                {
                    beans::PropertyValue aValue;
                    if (!(rEntry >>= aValue))
                    {
                        bConverted = false;
                        break;
                    }
                    aValues.push_back(aValue);
                }
                if (bConverted)
                {
                    rArguments.insert(rArguments.end(), aValues.begin(), aValues.end());
                    continue;
                }
            }
        }
        rArguments.push_back(rValue);
    }
}

/** Filter options the command line passes as one JSON text.

    The command line has no typed FilterData: it hands the same values over as
    one text named "FilterOptions" whose keys are the FilterData names (the PDF
    filter reads and decodes it the same way).  The text is only read when the
    caller supplied no FilterData at all, so a typed FilterData always wins, and
    only when it is a JSON object: a filter options string of another filter is
    left to that filter. */
void appendJsonFilterOptions(const uno::Sequence<beans::PropertyValue>& rDescriptor,
                             std::vector<beans::PropertyValue>& rArguments)
{
    bool bHasFilterData = false;
    OUString aOptions;
    for (const auto& rValue : rDescriptor)
    {
        if (rValue.Name == "FilterData")
            bHasFilterData = true;
        else if (rValue.Name == "FilterOptions")
            rValue.Value >>= aOptions;
    }
    if (bHasFilterData || !aOptions.startsWith("{"))
        return;
    try
    {
        std::vector<beans::PropertyValue> aValues
            = comphelper::JsonToPropertyValues(aOptions.toUtf8());
        rArguments.insert(rArguments.end(), aValues.begin(), aValues.end());
        debugLog(u"ofd-export: "_ustr + OUString::number(aValues.size())
                 + u" option(s) from the FilterOptions JSON text"_ustr);
    }
    catch (const boost::property_tree::json_parser::json_parser_error& rError)
    {
        SAL_WARN("filter.ofd", "Unable to decode the FilterOptions JSON text: "
                                   << rError.message());
    }
}

bool ExportFilter::exportDocument(const uno::Sequence<beans::PropertyValue>& rDescriptor)
{
    maFailureStage.clear();
    mnFailurePage = 0;
    maFailureMessage.clear();
    // A cancellation only belongs to the run it was issued for.  Clearing it
    // also makes a retry through the same filter instance possible after a
    // cancelled export.
    mbCancelled = false;

    OUString aTargetURL;
    uno::Reference<io::XOutputStream> xOutStream;
    uno::Reference<task::XStatusIndicator> xStatusIndicator;
    // A presentation keeps hidden slides in the page sequence; like the PDF
    // export they stay out of the output unless the caller asks for them.
    bool bExportHiddenSlides = false;
    // An explicit selection replaces the whole document, exactly like the PDF
    // export.  A spreadsheet uses it to export cells, a sheet or a hidden sheet
    // that the default pagination leaves out.
    uno::Any aSelectedContent;
    // Presenter notes pages are a second page set of a presentation, with the
    // option names and the order of the PDF export.  Both stay off by default,
    // so a caller that does not ask for them gets the slides alone.
    bool bExportNotesPages = false;
    bool bExportOnlyNotesPages = false;
    std::vector<beans::PropertyValue> aArguments;
    collectArguments(rDescriptor, aArguments);
    appendJsonFilterOptions(rDescriptor, aArguments);
    if (debugEnabled())
    {
        debugLog(u"ofd-export: arguments after flattening: "_ustr
                 + OUString::number(aArguments.size()));
        for (const auto& rValue : aArguments)
        {
            OUString aText;
            if (rValue.Value >>= aText)
                debugLog(u"ofd-export:   "_ustr + rValue.Name + u" = "_ustr + aText);
            else
                debugLog(u"ofd-export:   "_ustr + rValue.Name + u" = <object>"_ustr);
        }
    }
    for (const auto& rValue : aArguments)
    {
        if (rValue.Name == "FileName" || rValue.Name == "URL")
            rValue.Value >>= aTargetURL;
        else if (rValue.Name == "OutputStream")
            rValue.Value >>= xOutStream;
        else if (rValue.Name == "StatusIndicator")
            rValue.Value >>= xStatusIndicator;
        else if (rValue.Name == "ExportHiddenSlides")
            rValue.Value >>= bExportHiddenSlides;
        else if (rValue.Name == "ExportNotesPages")
            rValue.Value >>= bExportNotesPages;
        else if (rValue.Name == "ExportOnlyNotesPages")
            rValue.Value >>= bExportOnlyNotesPages;
        else if (rValue.Name == "Selection")
            aSelectedContent = rValue.Value;
    }
    if (aTargetURL.isEmpty() && !xOutStream.is())
        return fail(u"arguments"_ustr, 0, u"No target file was given for the OFD export"_ustr);

    uno::Reference<view::XRenderable> xRenderable(mxDocument, uno::UNO_QUERY);
    if (!xRenderable.is())
        return fail(u"document"_ustr, 0,
                    u"The document does not support XRenderable, cannot export OFD"_ustr);

    // Without an explicit selection the pagination covers the whole document:
    // every sheet of a spreadsheet, every page of a text document.
    uno::Any aSelection;
    if (aSelectedContent.hasValue())
        aSelection = aSelectedContent;
    else
        aSelection <<= mxDocument;

    // The recording device receives the drawing operations of every page.  It
    // is part of the render options from the first call on, because the modules
    // use it while they prepare the pagination: Writer adapts its layout to the
    // render device and sd materialises deferred OFD reader pages.
    ScopedVclPtrInstance<VirtualDevice> aDevice(DeviceFormat::WITHOUT_ALPHA);
    // The modules snap painted geometry to whole pixels of the paint device:
    // Writer quantises table borders and cell rectangles, Calc and Impress do
    // the same for cell and shape borders.  A virtual device without a
    // reference device reports the screen resolution, so a 0.02 cm Writer
    // table border was recorded one 96 dpi pixel (0.26 mm) wide instead of
    // 0.19 mm and adjacent cell rectangles moved by up to half a pixel.  The
    // PDF export paints on a 720 dpi reference device
    // (PDFWriterImpl::PDFWriterImpl()), so the OFD recording uses the same one
    // and keeps the border widths and positions of the document.
    aDevice->SetReferenceDevice(VirtualDevice::RefDevMode::PDF1);
    aDevice->SetMapMode(MapMode(MapUnit::Map100thMM));
    aDevice->EnableOutput(false);
    rtl::Reference<VCLXDevice> xDevice(new VCLXDevice);
    xDevice->SetOutputDevice(aDevice.get());

    // The navigation data of the pages is collected the way the PDF export
    // collects it: the render device carries a vcl::PDFExtOutDevData while the
    // pages are rendered.  Writer writes the outline, the bookmarks and the
    // hyperlinks of its layout into it (SwEnhancedPDFExportHelper) and the
    // drawinglayer records the URL fields of an EditEngine, so a module that
    // knows where a heading or a link ends up hands the data over here instead
    // of the exporter guessing pages and rectangles.  The recording is read once
    // after the last page; the guard detaches it before the device goes away.
    std::unique_ptr<vcl::PDFExtOutDevData> pPdfData(new vcl::PDFExtOutDevData(*aDevice));
    pPdfData->SetIsExportBookmarks(true);
    // Notes and page transitions of the PDF export have no OFD equivalent, and
    // the PDF export records them only when a caller asks for them.
    pPdfData->SetIsExportNotes(false);
    pPdfData->SetIsExportTransitionEffects(false);
    // A continuous gradient is one path with an AxialShd/RadialShd fill here, so
    // the recording has to keep the VCL gradient action.  The PDF writer asks
    // for the opposite (drawinglayer decomposes the gradient into single colour
    // polygons for a better shading), which would replace every vector gradient
    // of a Draw/Impress/Calc page by hundreds of filled paths.
    pPdfData->SetIsDecomposeGradients(false);
    comphelper::ScopeGuard aExtDataGuard([&] { aDevice->SetExtOutDevData(nullptr); });

    std::vector<beans::PropertyValue> aRenderOptionsVector{
        comphelper::makePropertyValue(u"RenderDevice"_ustr,
                                      uno::Reference<awt::XDevice>(xDevice)),
        comphelper::makePropertyValue(u"ExportNotesPages"_ustr, false),
        // Deferred page materialisation: a document that still shows reader
        // previews must deliver the current document content.
        comphelper::makePropertyValue(u"MaterializeDeferredPages"_ustr, true),
        // Writer marks the first and the last page of an export the same way the
        // PDF export does: it prepares the document while the first page is
        // rendered and releases the temporary view state after the last one.
        comphelper::makePropertyValue(u"IsFirstPage"_ustr, true),
        comphelper::makePropertyValue(u"IsLastPage"_ustr, false),
        // Empty pages of Writer are part of the page sequence (a page style can
        // insert them for left/right pages); skipping them would renumber the
        // pages, so every page of the pagination is exported.  Writer reads the
        // PDF export option name.
        comphelper::makePropertyValue(u"IsSkipEmptyPages"_ustr, false),
        // Every page of a fixed-layout document keeps its own paper size, which
        // is what the page reports as its PhysicalBox.
        comphelper::makePropertyValue(u"PerPageSize"_ustr, true),
        // Presentations draw hidden slides only when this option is set; the
        // exporter also uses it to select the pages of the output.
        comphelper::makePropertyValue(u"ExportHiddenSlides"_ustr, bExportHiddenSlides),
    };
    // Print options of a spreadsheet: "Print all sheets / selected sheets /
    // selected cells", the page range of the "Pages" field, the even/odd
    // choice, one page per sheet, the selected sheets flag and the suppressed
    // empty pages are read by Calc from the render options.  They are forwarded
    // with the names and the types Calc reads (ScModelObj::FillRenderMarkData(),
    // ScModelObj::getRendererCount()) and the names the PDF export uses for the
    // two options it knows, so that a caller can ask for the page set it would
    // get from the print dialog.  Nothing is added without a value from the
    // caller, so the default export keeps the pagination of the PDF export: all
    // sheets, all pages, even and odd pages, empty pages suppressed.
    forwardOption<sal_Int32>(aArguments, u"PrintContent"_ustr, aRenderOptionsVector);
    // PrintRange and PageRange are a pair: the first one is the "pages" radio
    // button of the print dialog, the second one the content of its field.  Both
    // have to reach Calc with the type it reads them with, so the default below
    // follows the result of the type check and not the presence of an argument
    // with that name: a PageRange of another type (a number instead of a string)
    // is dropped above, and then the caller did not name pages at all.
    const bool bPrintRange
        = forwardOption<sal_Int32>(aArguments, u"PrintRange"_ustr, aRenderOptionsVector);
    const bool bPageRange
        = forwardOption<OUString>(aArguments, u"PageRange"_ustr, aRenderOptionsVector);
    forwardOption<sal_Int32>(aArguments, u"EvenOdd"_ustr, aRenderOptionsVector);
    forwardOption<bool>(aArguments, u"SinglePageSheets"_ustr, aRenderOptionsVector);
    forwardOption<bool>(aArguments, u"IsOnlySelectedSheets"_ustr, aRenderOptionsVector);
    forwardOption<bool>(aArguments, u"IsSuppressEmptyPages"_ustr, aRenderOptionsVector);
    // Calc uses PageRange only while the "print the pages" choice of the print
    // dialog is active (PrintRange = 1); the PDF export can do without it because
    // it walks the range itself.  A caller that names pages means them, so the
    // choice is added when the caller did not state one that Calc can read.
    if (bPageRange && !bPrintRange)
    {
        aRenderOptionsVector.push_back(
            comphelper::makePropertyValue(u"PrintRange"_ustr, sal_Int32(1)));
    }
    // "Print selected sheets" needs the sheets a view has selected; Calc reads
    // them from this controller ("View" of the render options), the same way the
    // print job does.  A conversion has no view, so a caller that wants the
    // selected sheets has to pass one.  Without it the option resolves to all
    // sheets, which is also what the PDF export produces.
    forwardOption<uno::Reference<frame::XController>>(aArguments, u"View"_ustr,
                                                      aRenderOptionsVector);
    uno::Sequence<beans::PropertyValue> aRenderOptions
        = comphelper::containerToSequence(aRenderOptionsVector);

    // Presenter notes are a second page set of the same presentation, not a
    // second document: the option is forwarded to a presentation only, and a
    // document of another module exports its pages once.
    bool bNotesPages = bExportNotesPages && hasNotesPages(mxDocument);
    if (bNotesPages)
    {
        // The pagination of a selection is its single page of shapes, which has
        // no notes page; the PDF export drops the option in the same situation.
        uno::Reference<drawing::XShapes> xShapes;
        aSelectedContent >>= xShapes;
        bNotesPages = !xShapes.is();
    }
    const bool bNotesOnly = bNotesPages && bExportOnlyNotesPages;

    // Pagination first: without a page count nothing can be exported and
    // nothing may be written.  Every pass is counted with the option it renders
    // with, so slides and their notes pages may differ in number.
    auto countRenderers = [&](bool bNotesPass, sal_Int32& rCount) {
        setOptionValue(aRenderOptions, u"ExportNotesPages"_ustr, uno::Any(bNotesPass));
        try
        {
            rCount = xRenderable->getRendererCount(aSelection, aRenderOptions);
            return true;
        }
        catch (const uno::Exception& rError)
        {
            return fail(u"page-count"_ustr, 0, errorText(rError));
        }
        catch (...)
        {
            return fail(u"page-count"_ustr, 0, u"unknown error while paginating"_ustr);
        }
    };
    sal_Int32 nSlideCount = 0;
    sal_Int32 nNotesCount = 0;
    if (!bNotesOnly && !countRenderers(false, nSlideCount))
        return false;
    if (bNotesPages && !countRenderers(true, nNotesCount))
        return false;

    // The renderers of the slides pass in the order of the output.  A text
    // document paginates the whole document and leaves the selection of a page
    // range to its caller, every other module has already applied the options of
    // its print dialog to the pagination (see appliesPageRangeWhilePaging()).
    const std::vector<sal_Int32> aSlideRenderers
        = renderersToRender(nSlideCount, aArguments, !appliesPageRangeWhilePaging(mxDocument));
    // A page range that names no page of the document (an empty or invalid value)
    // leaves nothing to write, like a document without a page.
    if (!bNotesOnly && nSlideCount > 0 && aSlideRenderers.empty())
        return fail(u"page-count"_ustr, 0,
                    u"The page range selects no page of the document"_ustr);

    const sal_Int32 nRendererCount = sal_Int32(aSlideRenderers.size()) + nNotesCount;
    if (nRendererCount <= 0)
        return fail(u"page-count"_ustr, 0, u"The document has no page to export"_ustr);

    // The package is collected in memory and only written to a temporary file
    // once every page could be rendered and mapped.
    utl::TempFileNamed aTempFile;
    aTempFile.EnableKillingFile();
    Package aPackage;

    bool bProgress = false;
    if (xStatusIndicator.is())
    {
        xStatusIndicator->start(u"OFD"_ustr, nRendererCount);
        bProgress = true;
    }
    // Whatever happens while the pages are rendered, the progress indicator is
    // closed and the recording device is left in a usable state.
    comphelper::ScopeGuard aProgressGuard([&] {
        if (bProgress)
        {
            bProgress = false;
            xStatusIndicator->end();
        }
    });

    sal_Int32 nMappedPages = 0;
    // Pages of the output, which can be fewer than the renderers: hidden slides
    // and, on request, empty pages are not part of the package.
    sal_Int32 nExportedPages = 0;
    // Renderer index of the slides pass to exported page index (-1 when a page
    // is not written).  The notes pass does not fill it: the outline and the
    // links of a presentation address its slides, which keep their page index at
    // the start of the package.
    std::vector<sal_Int32> aRendererPages(size_t(nSlideCount), -1);
    // Page number a module recorded while it rendered to the page of the package
    // (-1 when the page is not written).  A module numbers the pages it records
    // with the position in the page set of the output, so the two mappings are the
    // same unless a page range selects the pages.
    std::vector<sal_Int32> aRecordedPages;
    // Renderers of all passes, in export order: the page number of a failure and
    // the value of the progress indicator.
    sal_Int32 nRendered = 0;
    // The slides first, then their notes pages appended: the page order of the
    // PDF export with the same two options.
    for (const bool bNotesPass : { false, true })
    {
        if (bNotesPass ? !bNotesPages : bNotesOnly)
            continue;
        // Every pass renders with its own page kind; the last pagination call
        // left its option value behind.
        setOptionValue(aRenderOptions, u"ExportNotesPages"_ustr, uno::Any(bNotesPass));
        // The navigation data addresses the pages of the document.  The notes
        // pages of a presentation are a second page set whose outline and links
        // would address the slides, so they record none.
        aDevice->SetExtOutDevData(bNotesPass ? nullptr : pPdfData.get());
        // The renderers of this pass in the order of the output.
        const std::vector<sal_Int32> aPassRenderers
            = bNotesPass ? renderersToRender(nNotesCount, aArguments, false) : aSlideRenderers;
        const sal_Int32 nPageCount = sal_Int32(aPassRenderers.size());
        for (sal_Int32 nSlot = 0; nSlot < nPageCount; ++nSlot)
        {
            const sal_Int32 nPage = aPassRenderers[size_t(nSlot)];
            ++nRendered;
            if (mbCancelled)
                return fail(u"cancel"_ustr, nRendered,
                            u"The export was cancelled before the page was rendered"_ustr);

            // Writer keeps a rendering scope open across the pages of one export.
            const bool bFirstPage = nSlot == 0;
            const bool bLastPage = nSlot + 1 == nPageCount;
            setOptionValue(aRenderOptions, u"IsFirstPage"_ustr, uno::Any(bFirstPage));
            setOptionValue(aRenderOptions, u"IsLastPage"_ustr, uno::Any(bLastPage));
            // The page the module is drawing, for the link areas it records
            // itself (a presentation records the click interaction of a shape
            // with the page it is on, SwEnhancedPDFExportHelper numbers the pages
            // of a text document in the page set of the output): that position,
            // which aRecordedPages maps to the page of the package.
            pPdfData->SetCurrentPageNumber(nSlot);

            uno::Sequence<beans::PropertyValue> aRenderer;
            try
            {
                aRenderer = xRenderable->getRenderer(nPage, aSelection, aRenderOptions);
            }
            catch (const uno::Exception& rError)
            {
                return fail(u"page-geometry"_ustr, nRendered, errorText(rError));
            }
            awt::Size aPageSize;
            // A module can mark a page as excluded from a normal export (a hidden
            // slide of a presentation, and with it the notes page of the slide).
            // Modules that do not report the property have no such pages.
            bool bExcluded = false;
            for (const auto& rProperty : aRenderer)
            {
                if (rProperty.Name == "PageSize")
                    rProperty.Value >>= aPageSize;
                else if (rProperty.Name == "IsExcluded")
                    rProperty.Value >>= bExcluded;
            }
            if (bExcluded && !bExportHiddenSlides)
            {
                debugLog(u"ofd-export: page "_ustr + OUString::number(nRendered) + u"/"_ustr
                         + OUString::number(nRendererCount) + u" is hidden and not exported"_ustr);
                if (xStatusIndicator.is())
                    xStatusIndicator->setValue(nRendered);
                if (!bNotesPass)
                    aRecordedPages.push_back(-1);
                continue;
            }
            if (aPageSize.Width <= 0 || aPageSize.Height <= 0)
                return fail(u"page-geometry"_ustr, nRendered,
                            u"The page reports no usable size"_ustr);
            const double nWidthMM = aPageSize.Width / 100.0;
            const double nHeightMM = aPageSize.Height / 100.0;

            GDIMetaFile aMetaFile;
            {
                // Both the recording and the device stack are restored even when
                // the renderer throws after it has already drawn part of the page.
                bool bRecording = false;
                comphelper::ScopeGuard aRecordingGuard([&] {
                    if (!bRecording)
                        return;
                    bRecording = false;
                    aDevice->Pop();
                    aMetaFile.Stop();
                });
                aMetaFile.Record(aDevice.get());
                aDevice->Push();
                bRecording = true;
                try
                {
                    // The acceptance run reads these flags from the LO_OFD_DEBUG
                    // log and checks that the first page of the export is
                    // rendered with IsFirstPage and the last one with IsLastPage
                    // (and no other page with either).
                    debugLog(u"ofd-export: render page "_ustr
                             + OUString::number(nSlot + 1) + u"/"_ustr
                             + OUString::number(nPageCount) + u" (renderer "_ustr
                             + OUString::number(nPage) + u"), first="_ustr
                             + (bFirstPage ? u"true"_ustr : u"false"_ustr)
                             + u", last="_ustr
                             + (bLastPage ? u"true"_ustr : u"false"_ustr)
                             + (bNotesPass ? u" (notes)"_ustr : u""_ustr));
                    xRenderable->render(nPage, aSelection, aRenderOptions);
                }
                catch (const uno::Exception& rError)
                {
                    return fail(u"page-render"_ustr, nRendered, errorText(rError));
                }
                catch (...)
                {
                    return fail(u"page-render"_ustr, nRendered,
                                u"unknown error while rendering the page"_ustr);
                }
                bRecording = false;
                aDevice->Pop();
                aMetaFile.Stop();
            }
            aMetaFile.WindStart();

            sal_Int32 nObjects = 0;
            {
                aPackage.startPage(nWidthMM, nHeightMM);
                bool bPageOpen = true;
                comphelper::ScopeGuard aPageGuard([&] {
                    if (!bPageOpen)
                        return;
                    bPageOpen = false;
                    aPackage.endPage();
                });
                // The recording device knows its own resolution; the text
                // decoration metrics of VCL are computed from whole device
                // pixels of it, so the mapper needs the same numbers.
                MetaFileMapper aMapper(aPackage, nExportedPages, nWidthMM, nHeightMM,
                                       aDevice->GetDPIX(), aDevice->GetDPIY());
                nObjects = aMapper.map(aMetaFile);
                bPageOpen = false;
                aPackage.endPage();
            }
            if (!bNotesPass)
            {
                aRendererPages[size_t(nPage)] = nExportedPages;
                aRecordedPages.push_back(nExportedPages);
            }
            ++nMappedPages;
            ++nExportedPages;
            debugLog(u"ofd-export: "_ustr + (bNotesPass ? u"notes page "_ustr : u"page "_ustr)
                     + OUString::number(nRendered) + u"/"_ustr
                     + OUString::number(nRendererCount) + u" -> "_ustr
                     + OUString::number(nExportedPages) + u", "_ustr
                     + OUString::number(sal_Int32(std::lround(nWidthMM * 100.0)))
                     + u" x "_ustr
                     + OUString::number(sal_Int32(std::lround(nHeightMM * 100.0)))
                     + u" (1/100 mm), "_ustr
                     + OUString::number(nObjects) + u" object(s)"_ustr);
            if (xStatusIndicator.is())
                xStatusIndicator->setValue(nRendered);
        }
    }

    // The last page may have been rendered and mapped completely and the
    // cancellation still arrived during the last page.
    if (mbCancelled)
        return fail(u"cancel"_ustr, nMappedPages,
                    u"The export was cancelled after the last page was mapped"_ustr);

    // A document whose every page was skipped has no package to write; an OFD
    // without pages would be rejected by readers.
    if (nExportedPages == 0)
        return fail(u"page-count"_ustr, 0,
                    u"Every page of the document was skipped, there is nothing to export"_ustr);

    applyDocumentProperties(mxDocument, aPackage);

    // Outlines (the slide list of a presentation, the heading tree of a text
    // document) and the link areas of the pages are read from the document model
    // and from the navigation data the modules recorded while they rendered.
    // A document that provides neither exports without an outline and without
    // annotations.  A notes only export has no slide page to address, so the
    // empty renderer map yields no outline and no link either.
    applyNavigation(mxDocument, aSelection, aRendererPages, aRecordedPages, pPdfData.get(),
                    aPackage);

    // Test hook: the acceptance suite checks that a failed export leaves the
    // previous target content untouched.
    if (std::getenv("LO_OFD_FAIL_EXPORT"))
        aPackage.failNextStoreForTest();

    OUString aError;
    if (!aPackage.store(aTempFile.GetURL(), aError))
        return fail(u"package"_ustr, 0, aError);

    std::vector<sal_uInt8> aContent;
    if (!readFile(aTempFile.GetURL(), aContent))
        return fail(u"package"_ustr, 0, u"Unable to read back the created OFD package"_ustr);

    // The complete package now exists.  Nothing is delivered before this point,
    // so an interrupted export never leaves a partial OFD behind.
    if (mbCancelled)
        return fail(u"cancel"_ustr, nMappedPages,
                    u"The export was cancelled after the package was created"_ustr);

    if (bProgress)
    {
        // Closing the progress indicator takes away the last source of a new
        // cancellation; the final check below covers a cancel that raced in.
        bProgress = false;
        xStatusIndicator->end();
    }
    if (mbCancelled)
        return fail(u"cancel"_ustr, nMappedPages,
                    u"The export was cancelled before the package was delivered"_ustr);

    // Commit point of the export: from here on the target is replaced.
    bool bDelivered = false;
    if (xOutStream.is())
    {
        // sfx2 replaces the target with the content of this stream only after a
        // successful export, so the whole package is written at once.
        bDelivered = writeStream(xOutStream, aContent);
    }
    else
    {
        bDelivered = osl::File::replace(aTempFile.GetURL(), aTargetURL) == osl::File::E_None;
    }
    if (!bDelivered)
        return fail(u"delivery"_ustr, 0,
                    xOutStream.is()
                        ? u"Unable to write the OFD package to the output stream; the stream may "
                          u"already hold data and the caller has to discard it"_ustr
                        : u"Unable to deliver the OFD package to "_ustr + aTargetURL);
    debugLog(u"ofd-export: delivered "_ustr + OUString::number(aContent.size())
             + u" byte(s), stream "_ustr + (xOutStream.is() ? u"yes"_ustr : u"no"_ustr));

    for (const auto& rWarning : aPackage.getWarnings())
    {
        SAL_INFO("filter.ofd", "Page " << rWarning.page + 1 << ": " << rWarning.kind << ": "
                                       << rWarning.detail);
    }
    return true;
}
}
