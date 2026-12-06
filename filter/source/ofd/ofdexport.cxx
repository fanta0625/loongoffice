/* This file is part of the LibreOffice project.
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/. */

#include "ofdexport.hxx"

#include "metafilemapper.hxx"

#include <filter/ofd/OfdPackage.hxx>

#include <com/sun/star/awt/Size.hpp>
#include <com/sun/star/awt/XDevice.hpp>
#include <com/sun/star/beans/PropertyValue.hpp>
#include <com/sun/star/io/XOutputStream.hpp>
#include <com/sun/star/view/XRenderable.hpp>

#include <comphelper/propertyvalue.hxx>
#include <comphelper/sequence.hxx>
#include <cppuhelper/supportsservice.hxx>
#include <osl/file.hxx>
#include <sal/log.hxx>
#include <tools/stream.hxx>
#include <unotools/tempfile.hxx>
#include <vcl/gdimtf.hxx>
#include <vcl/svapp.hxx>
#include <vcl/virdev.hxx>
#include <toolkit/awt/vclxdevice.hxx>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <vector>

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
        SAL_WARN("filter.ofd", "Unable to deliver the OFD package: " << rError.Message);
        debugLog(u"ofd-export: writing the package failed: "_ustr + rError.Message);
        return false;
    }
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

sal_Bool SAL_CALL ExportFilter::filter(const uno::Sequence<beans::PropertyValue>& rDescriptor)
{
    SolarMutexGuard aGuard;
    debugLog(u"ofd-export: start, "_ustr + OUString::number(rDescriptor.getLength())
             + u" argument(s)"_ustr);
    for (const auto& rValue : rDescriptor)
    {
        OUString aText;
        if (rValue.Value >>= aText)
            debugLog(u"ofd-export:   "_ustr + rValue.Name + u" = "_ustr + aText);
        else
            debugLog(u"ofd-export:   "_ustr + rValue.Name + u" = <object>"_ustr);
    }
    const bool bResult = exportDocument(rDescriptor);
    debugLog(u"ofd-export: finished: "_ustr + (bResult ? u"success"_ustr : u"failure"_ustr));
    return bResult;
}

bool ExportFilter::exportDocument(const uno::Sequence<beans::PropertyValue>& rDescriptor)
{
    OUString aTargetURL;
    const OUString aTitle;
    const OUString aAuthor;
    uno::Reference<io::XOutputStream> xOutStream;
    uno::Reference<task::XStatusIndicator> xStatusIndicator;
    for (const auto& rValue : rDescriptor)
    {
        if (rValue.Name == "FileName" || rValue.Name == "URL")
            rValue.Value >>= aTargetURL;
        else if (rValue.Name == "OutputStream")
            rValue.Value >>= xOutStream;
        else if (rValue.Name == "StatusIndicator")
            rValue.Value >>= xStatusIndicator;
    }
    if (aTargetURL.isEmpty())
    {
        SAL_WARN("filter.ofd", "No target file was given for the OFD export");
        return false;
    }

    uno::Reference<view::XRenderable> xRenderable(mxDocument, uno::UNO_QUERY);
    if (!xRenderable.is())
    {
        SAL_WARN("filter.ofd", "The document does not support XRenderable, cannot export OFD");
        return false;
    }

    // Keep the previous content of the target so that a failed or cancelled
    // export can be handed back unchanged.
    std::vector<sal_uInt8> aPreviousContent;
    const bool bHadTarget = readFile(aTargetURL, aPreviousContent);

    uno::Any aSelection;
    aSelection <<= mxDocument;

    std::vector<beans::PropertyValue> aRenderOptionsVector{
        comphelper::makePropertyValue(u"ExportNotesPages"_ustr, false),
        // Deferred page materialisation: a document that still shows reader
        // previews must deliver the current document content.
        comphelper::makePropertyValue(u"MaterializeDeferredPages"_ustr, true),
    };
    uno::Sequence<beans::PropertyValue> aRenderOptions
        = comphelper::containerToSequence(aRenderOptionsVector);

    const sal_Int32 nPageCount = xRenderable->getRendererCount(aSelection, aRenderOptions);
    if (nPageCount <= 0)
    {
        SAL_WARN("filter.ofd", "The document has no page to export");
        return false;
    }

    // The recording device receives the drawing operations of every page.
    ScopedVclPtrInstance<VirtualDevice> aDevice(DeviceFormat::WITHOUT_ALPHA);
    aDevice->SetMapMode(MapMode(MapUnit::Map100thMM));
    aDevice->EnableOutput(false);
    rtl::Reference<VCLXDevice> xDevice(new VCLXDevice);
    xDevice->SetOutputDevice(aDevice.get());
    aRenderOptionsVector.push_back(
        comphelper::makePropertyValue(u"RenderDevice"_ustr, uno::Reference<awt::XDevice>(xDevice)));
    aRenderOptions = comphelper::containerToSequence(aRenderOptionsVector);

    utl::TempFileNamed aTempFile;
    aTempFile.EnableKillingFile();
    Package aPackage;
    if (xStatusIndicator.is())
        xStatusIndicator->start(u"OFD"_ustr, nPageCount);

    bool bCancelled = false;
    for (sal_Int32 nPage = 0; nPage < nPageCount; ++nPage)
    {
        if (mbCancelled)
        {
            bCancelled = true;
            break;
        }
        uno::Sequence<beans::PropertyValue> aRenderer
            = xRenderable->getRenderer(nPage, aSelection, aRenderOptions);
        awt::Size aPageSize;
        for (const auto& rProperty : aRenderer)
        {
            if (rProperty.Name == "PageSize")
            {
                rProperty.Value >>= aPageSize;
                break;
            }
        }
        if (aPageSize.Width <= 0 || aPageSize.Height <= 0)
        {
            SAL_WARN("filter.ofd", "Page " << nPage + 1 << " reports no usable size");
            bCancelled = true;
            break;
        }
        const double nWidthMM = aPageSize.Width / 100.0;
        const double nHeightMM = aPageSize.Height / 100.0;

        GDIMetaFile aMetaFile;
        aMetaFile.Record(aDevice.get());
        aDevice->Push();
        try
        {
            xRenderable->render(nPage, aSelection, aRenderOptions);
        }
        catch (const uno::Exception& rError)
        {
            SAL_WARN("filter.ofd", "Rendering page " << nPage + 1 << " failed: "
                                                     << rError.Message);
        }
        aDevice->Pop();
        aMetaFile.Stop();
        aMetaFile.WindStart();

        aPackage.startPage(nWidthMM, nHeightMM);
        MetaFileMapper aMapper(aPackage, nPage, nWidthMM, nHeightMM);
        const sal_Int32 nObjects = aMapper.map(aMetaFile);
        aPackage.endPage();
        debugLog(u"ofd-export: page "_ustr + OUString::number(nPage + 1) + u"/"_ustr
                 + OUString::number(nPageCount) + u" "_ustr
                 + OUString::number(sal_Int32(std::lround(nWidthMM * 100.0)))
                 + u" x "_ustr
                 + OUString::number(sal_Int32(std::lround(nHeightMM * 100.0)))
                 + u" (1/100 mm), "_ustr
                 + OUString::number(nObjects) + u" object(s)"_ustr);
        if (xStatusIndicator.is())
            xStatusIndicator->setValue(nPage + 1);
    }
    if (xStatusIndicator.is())
        xStatusIndicator->end();

    if (bCancelled)
    {
        if (xOutStream.is() && bHadTarget)
            writeStream(xOutStream, aPreviousContent);
        return false;
    }

    aPackage.setCreator(u"LoongOffice"_ustr);
    (void)aAuthor;
    (void)aTitle;

    // Test hook: the acceptance suite checks that a failed export leaves the
    // previous target content untouched.
    if (std::getenv("LO_OFD_FAIL_EXPORT"))
        aPackage.failNextStoreForTest();

    OUString aError;
    if (!aPackage.store(aTempFile.GetURL(), aError))
    {
        SAL_WARN("filter.ofd", "Unable to create the OFD package: " << aError);
        debugLog(u"ofd-export: package creation failed: "_ustr + aError);
        if (xOutStream.is() && bHadTarget)
            writeStream(xOutStream, aPreviousContent);
        return false;
    }

    std::vector<sal_uInt8> aContent;
    if (!readFile(aTempFile.GetURL(), aContent))
    {
        SAL_WARN("filter.ofd", "Unable to read back the created OFD package");
        debugLog(u"ofd-export: reading back the package failed"_ustr);
        if (xOutStream.is() && bHadTarget)
            writeStream(xOutStream, aPreviousContent);
        return false;
    }

    bool bDelivered = false;
    if (xOutStream.is())
    {
        // sfx2 replaces the target with the content of this stream only after a
        // successful export.
        bDelivered = writeStream(xOutStream, aContent);
    }
    else
    {
        bDelivered
            = osl::File::replace(aTempFile.GetURL(), aTargetURL) == osl::File::E_None;
    }
    if (!bDelivered)
        SAL_WARN("filter.ofd", "Unable to deliver the OFD package to " << aTargetURL);
    debugLog(u"ofd-export: delivered "_ustr + OUString::number(aContent.size())
             + u" byte(s), stream "_ustr + (xOutStream.is() ? u"yes"_ustr : u"no"_ustr));

    for (const auto& rWarning : aPackage.getWarnings())
    {
        SAL_INFO("filter.ofd", "Page " << rWarning.page + 1 << ": " << rWarning.kind << ": "
                                       << rWarning.detail);
    }
    return bDelivered;
}
}
