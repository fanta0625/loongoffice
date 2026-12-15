/* -*- Mode: C++; tab-width: 4; indent-tabs-mode: nil; c-basic-offset: 4 -*- */
/*
 * This file is part of the LibreOffice project.
 *
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 *
 * This file incorporates work covered by the following license notice:
 *
 *   Licensed to the Apache Software Foundation (ASF) under one or more
 *   contributor license agreements. See the NOTICE file distributed
 *   with this work for additional information regarding copyright
 *   ownership. The ASF licenses this file to you under the Apache
 *   License, Version 2.0 (the "License"); you may not use this file
 *   except in compliance with the License. You may obtain a copy of
 *   the License at http://www.apache.org/licenses/LICENSE-2.0 .
 */


#include "pdfiadaptor.hxx"
#include <config_features.h>
#include "filterdet.hxx"
#include <saxemitter.hxx>
#include <odfemitter.hxx>
#include "inc/wrapper.hxx"
#include <pdfiprocessor.hxx>

#include <osl/file.h>
#include <sal/log.hxx>
#include <rtl/ref.hxx>
#include <vcl/svapp.hxx>

#include <cppuhelper/supportsservice.hxx>
#include <com/sun/star/lang/IllegalArgumentException.hpp>
#include <com/sun/star/lang/XMultiComponentFactory.hpp>
#include <com/sun/star/io/XSeekable.hpp>
#include <comphelper/diagnose_ex.hxx>

#include <memory>
#if HAVE_FEATURE_LOONGOFFICE_PDF_FAST
#include <chrono>
#include <cstdint>
#include <editcontrol.hxx>
#endif

using namespace com::sun::star;


namespace pdfi
{
namespace
{
#if HAVE_FEATURE_LOONGOFFICE_PDF_FAST
// Thrown by the replay emitter at a clean checkpoint; caught in
// PDFIRawAdaptor::importer() before any UNO frame is crossed. The SAX calls
// it guards are C++ calls made from PDFIProcessor::resumeEmit().
struct ReplayPaused
{
};

// Private pdf-fast replay only. The staged page is rebuilt as thousands of
// SAX callbacks on the UI thread; pumping the event loop in short slices lets
// a real page switch or edit-mode exit update the owner's task token without
// blocking the UI. Ordinary mouse/repaint traffic is dispatched but does not
// cancel. Pumping may re-enter document code; pdffast guards its own
// scheduling against that (processEdits defers while staging is in flight).
//
// Input is only recorded here. The actual abandon happens at the next
// checkpoint, where the SAX stream is between two page children and the walk
// can continue later without re-emitting anything (see
// PDFIProcessor::beginEmit). That turns an input interrupt into a pause plus
// resume instead of a full re-parse and re-emit.
class InterruptibleEmitter final : public XmlEmitter
{
    XmlEmitterSharedPtr m_wrapped;
    std::chrono::steady_clock::time_point m_polled;
    std::chrono::steady_clock::time_point m_yielded;
    std::chrono::steady_clock::time_point m_pauseDetected{};
    unsigned m_polls = 0;
    unsigned m_checkpoints = 0;
    bool m_pauseRequested = false;
    const char* m_pauseReason = "";
    const pdffast::EditTaskControl* m_control = nullptr;

    void pause(const char* reason)
    {
        if (m_pauseRequested)
            return;
        m_pauseRequested = true;
        m_pauseReason = reason;
        m_pauseDetected = std::chrono::steady_clock::now();
        SAL_INFO("pdffast", "native-edit-emit-pause reason=" << reason << " polls=" << m_polls);
    }

    bool cancelled() const
    {
        return m_control && m_control->isCancelled();
    }

    void poll()
    {
        if (m_pauseRequested)
            return;
        const auto now = std::chrono::steady_clock::now();
        if (now - m_polled < std::chrono::milliseconds(8))
            return;
        m_polled = now;
        ++m_polls;
        // Only invalidating operations (page switch, leaving edit mode,
        // deleted target/view) cancel this task. Mouse movement, hover,
        // repaints, status updates and same-page scroll/zoom must never
        // interrupt conversion.
        if (cancelled())
        {
            pause("task-invalidated");
            return;
        }
        // A blocked UI thread never runs the event loop, so a page flip
        // requested by the user cannot reach the document. Pump the loop in
        // short slices; the next checkpoint then cleanly abandons the replay
        // only if the document marked this task stale.
        if (now - m_yielded < std::chrono::milliseconds(24))
            return;
        m_yielded = now;
        Application::Reschedule(false);
        if (cancelled())
            pause("task-invalidated");
    }

public:
    explicit InterruptibleEmitter(XmlEmitterSharedPtr wrapped)
        : m_wrapped(std::move(wrapped))
        , m_polled(std::chrono::steady_clock::now())
        , m_yielded(std::chrono::steady_clock::now())
    {
    }
    ~InterruptibleEmitter() override
    {
        SAL_INFO("pdffast", "native-edit-emitter polls="
                                << m_polls << " checkpoints=" << m_checkpoints
                                << " paused=" << m_pauseRequested);
    }
    void setControl(const pdffast::EditTaskControl* control) { m_control = control; }
    // Called when a paused replay continues: the instance is retained across
    // filter() calls, so the flag that ended the previous emit must be
    // cleared before the walk resumes, or the first checkpoint aborts at once.
    void restart()
    {
        m_pauseRequested = false;
        m_pauseDetected = {};
        m_polled = std::chrono::steady_clock::now();
        m_yielded = m_polled;
    }
    void beginTag(const char* tag, const PropertyMap& properties) override
    {
        poll();
        m_wrapped->beginTag(tag, properties);
    }
    void write(const OUString& text) override
    {
        poll();
        m_wrapped->write(text);
    }
    void endTag(const char* tag) override
    {
        poll();
        m_wrapped->endTag(tag);
    }
    void checkpoint(std::size_t nProgress) override
    {
        ++m_checkpoints;
        if (!m_pauseRequested)
            return;
        const auto delay = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - m_pauseDetected);
        SAL_INFO("pdffast", "native-edit-emit-abort reason="
                                << m_pauseReason << " progress=" << nProgress
                                << " delay_ms=" << delay.count() << " polls=" << m_polls
                                << " checkpoints=" << m_checkpoints);
        throw ReplayPaused();
    }
};
#endif
}

#if HAVE_FEATURE_LOONGOFFICE_PDF_FAST
// Retained state of a paused private replay. The interrupter concrete type is
// needed to restart it, so this lives after the anonymous namespace.
struct Replay
{
    std::shared_ptr<PDFIProcessor> sink;
    std::shared_ptr<InterruptibleEmitter> emitter;
};
#endif

PDFIHybridAdaptor::PDFIHybridAdaptor( const uno::Reference< uno::XComponentContext >& xContext ) :
    m_xContext( xContext )
{
}

// XFilter
sal_Bool SAL_CALL PDFIHybridAdaptor::filter( const uno::Sequence< beans::PropertyValue >& rFilterData )
{
    bool bRet = false;
    if( m_xModel.is() )
    {
        uno::Reference< io::XStream > xSubStream;
        OUString aPwd;
        const beans::PropertyValue* pAttribs = rFilterData.getConstArray();
        sal_Int32 nAttribs = rFilterData.getLength();
        sal_Int32 nPwPos = -1;
        for( sal_Int32 i = 0; i < nAttribs; i++ )
        {
            SAL_INFO("sdext.pdfimport", "filter: Attrib: " << pAttribs[i].Name
                    << " = " << (pAttribs[i].Value.has<OUString>()
                            ? pAttribs[i].Value.get<OUString>()
                            : u"<no string>"_ustr)
                    << "\n");
            if ( pAttribs[i].Name == "EmbeddedSubstream" )
                pAttribs[i].Value >>= xSubStream;
            else if ( pAttribs[i].Name == "Password" )
            {
                nPwPos = i;
                pAttribs[i].Value >>= aPwd;
            }
        }
        bool bAddPwdProp = false;
        if( ! xSubStream.is() )
        {
            uno::Reference< io::XInputStream > xInput;
            auto pAttr = std::find_if(rFilterData.begin(), rFilterData.end(),
                [](const beans::PropertyValue& rAttr) { return rAttr.Name == "InputStream"; });
            if (pAttr != rFilterData.end())
                pAttr->Value >>= xInput;
            if( xInput.is() )
            {
                // TODO(P2): extracting hybrid substream twice - once during detection, second time here
                uno::Reference< io::XSeekable > xSeek( xInput, uno::UNO_QUERY );
                if( xSeek.is() )
                    xSeek->seek( 0 );
                oslFileHandle aFile = nullptr;
                sal_uInt64 nWritten = 0;
                OUString aURL;
                if( osl_createTempFile( nullptr, &aFile, &aURL.pData ) == osl_File_E_None )
                {
                    SAL_INFO("sdext.pdfimport", "created temp file " << aURL);
                    const sal_Int32 nBufSize = 4096;
                    uno::Sequence<sal_Int8> aBuf(nBufSize);
                    // copy the bytes
                    sal_Int32 nBytes;
                    do
                    {
                        nBytes = xInput->readBytes( aBuf, nBufSize );
                        if( nBytes > 0 )
                        {
                            osl_writeFile( aFile, aBuf.getConstArray(), nBytes, &nWritten );
                            if( static_cast<sal_Int32>(nWritten) != nBytes )
                            {
                                xInput.clear();
                                break;
                            }
                        }
                    } while( nBytes == nBufSize );
                    osl_closeFile( aFile );
                    if( xInput.is() )
                    {
                        OUString aEmbedMimetype;
                        OUString aOrgPwd( aPwd );

                        xSubStream = getEmbeddedFile(aURL, aEmbedMimetype, aPwd, m_xContext,
                                                     rFilterData, true);
                        if (aEmbedMimetype.isEmpty()) {
                            xSubStream = getAdditionalStream(aURL, aEmbedMimetype, aPwd, m_xContext,
                                                             rFilterData, true);
                        }
                        if( aOrgPwd != aPwd )
                            bAddPwdProp = true;
                    }
                    osl_removeFile( aURL.pData );
                }
                else
                    xSubStream.clear();
            }
        }
        if( xSubStream.is() )
        {
            uno::Sequence< uno::Any > aArgs{ uno::Any(m_xModel), uno::Any(xSubStream) };

            SAL_INFO("sdext.pdfimport", "try to instantiate subfilter" );
            uno::Reference< document::XFilter > xSubFilter;
            try {
                xSubFilter.set(
                    m_xContext->getServiceManager()->createInstanceWithArgumentsAndContext(
                        u"com.sun.star.document.OwnSubFilter"_ustr,
                        aArgs,
                        m_xContext ),
                    uno::UNO_QUERY );
            }
            catch(const uno::Exception&)
            {
                TOOLS_INFO_EXCEPTION("sdext.pdfimport", "subfilter");
            }

            SAL_INFO("sdext.pdfimport", "subfilter: " << xSubFilter.get() );
            if( xSubFilter.is() )
            {
                if( bAddPwdProp )
                {
                    uno::Sequence<beans::PropertyValue> aFilterData( rFilterData );
                    if( nPwPos == -1 )
                    {
                        nPwPos = aFilterData.getLength();
                        aFilterData.realloc( nPwPos+1 );
                        aFilterData.getArray()[nPwPos].Name = "Password";
                    }
                    aFilterData.getArray()[nPwPos].Value <<= aPwd;
                    bRet = xSubFilter->filter( aFilterData );
                }
                else
                    bRet = xSubFilter->filter( rFilterData );
            }
        }
        else
            SAL_INFO("sdext.pdfimport", "PDFIAdaptor::filter: no embedded substream set" );
    }
    else
        SAL_INFO("sdext.pdfimport", "PDFIAdaptor::filter: no model set" );

    return bRet;
}

void SAL_CALL PDFIHybridAdaptor::cancel()
{
}

//XImporter
void SAL_CALL PDFIHybridAdaptor::setTargetDocument( const uno::Reference< lang::XComponent >& xDocument )
{
    SAL_INFO("sdext.pdfimport", "PDFIAdaptor::setTargetDocument" );
    m_xModel.set( xDocument, uno::UNO_QUERY );
    if( xDocument.is() && ! m_xModel.is() )
        throw lang::IllegalArgumentException();
}

OUString PDFIHybridAdaptor::getImplementationName()
{
    return u"org.libreoffice.comp.documents.HybridPDFImport"_ustr;
}

sal_Bool PDFIHybridAdaptor::supportsService(OUString const & ServiceName)
{
    return cppu::supportsService(this, ServiceName);
}

css::uno::Sequence<OUString> PDFIHybridAdaptor::getSupportedServiceNames()
{
    return {u"com.sun.star.document.ImportFilter"_ustr};
}

PDFIRawAdaptor::PDFIRawAdaptor( OUString const & implementationName, const uno::Reference< uno::XComponentContext >& xContext ) :
    m_implementationName(implementationName),
    m_xContext( xContext )
{
}

void PDFIRawAdaptor::setTreeVisitorFactory(const TreeVisitorFactorySharedPtr& rVisitorFactory)
{
    m_pVisitorFactory = rVisitorFactory;
}

PDFIRawAdaptor::~PDFIRawAdaptor()
{
#if HAVE_FEATURE_LOONGOFFICE_PDF_FAST
    // Dropping a paused replay closes the SAX stream (endDocument) while the
    // caller still holds the importer and the target document reference.
    m_pReplay.reset();
#endif
}

#if HAVE_FEATURE_LOONGOFFICE_PDF_FAST
bool PDFIRawAdaptor::replayRecorded(
    const OUString& rCommands, const OUString& rBinary,
    const uno::Reference<task::XStatusIndicator>& xStatus,
    const uno::Reference<xml::sax::XDocumentHandler>& rHdl,
    const pdffast::EditTaskControl* pControl)
{
    if (m_pReplay)
    {
        // Continue the paused replay: the tree, the open SAX stream and the
        // walk position all survived, so nothing already emitted is redone.
        // The emitter retained the pause flag that ended the last emit.
        m_pReplay->emitter->restart();
        m_pReplay->emitter->setControl(pControl);
        try
        {
            m_pReplay->sink->resumeEmit();
        }
        catch (const ReplayPaused&)
        {
            m_pReplay->emitter->setControl(nullptr);
            SAL_INFO("sdext.pdfimport", "staged PDF replay paused again");
            return false;
        }
        m_pReplay->emitter->setControl(nullptr);
        m_pReplay->sink->endEmit();
        m_pReplay.reset();
        return true;
    }
    if (m_bSaxStreamOpened)
    {
        // The previous attempt already opened the SAX stream and did not
        // pause, so it failed hard. That stream and its target document are
        // spent; report failure instead of feeding a second document into
        // them. The caller drops this session on a non-input failure.
        SAL_INFO("sdext.pdfimport", "staged PDF replay not resumable");
        return false;
    }

    auto sink = std::make_shared<PDFIProcessor>(xStatus, m_xContext);
    if (!xpdf_ImportFromRecorded(rCommands, rBinary, sink, m_xContext, /*interruptible*/ true,
                                 pControl))
        return false;

    auto emitter = std::make_shared<InterruptibleEmitter>(createSaxEmitter(rHdl));
    emitter->setControl(pControl);
    // The SaxEmitter constructor already started the document.
    m_bSaxStreamOpened = true;
    sink->beginEmit(*emitter, *m_pVisitorFactory);
    // Retain the session before walking, so a pause keeps both the parsed
    // tree and the open stream alive for the next call.
    m_pReplay = std::make_unique<Replay>();
    m_pReplay->sink = sink;
    m_pReplay->emitter = emitter;
    try
    {
        sink->resumeEmit();
    }
    catch (const ReplayPaused&)
    {
        m_pReplay->emitter->setControl(nullptr);
        SAL_INFO("sdext.pdfimport", "staged PDF replay paused without completing");
        return false;
    }
    m_pReplay->emitter->setControl(nullptr);
    sink->endEmit();
    m_pReplay.reset();
    return true;
}
#endif

bool PDFIRawAdaptor::parse( const uno::Reference<io::XInputStream>&       xInput,
                            const uno::Reference<task::XInteractionHandler>& xIHdl,
                            const OUString&                          rPwd,
                            const uno::Reference<task::XStatusIndicator>& xStatus,
                            const XmlEmitterSharedPtr&                    rEmitter,
                            const OUString&                          rURL,
                            const OUString&                          rFilterOptions )
{
    // container for metaformat
    auto pSink = std::make_shared<PDFIProcessor>(xStatus, m_xContext);

    bool bSuccess=false;

    if( xInput.is() )
        bSuccess = xpdf_ImportFromStream( xInput, pSink, xIHdl,
                                          rPwd, m_xContext, rFilterOptions );
    else
        bSuccess = xpdf_ImportFromFile( rURL, pSink, xIHdl,
                                        rPwd, m_xContext, rFilterOptions );

    if( bSuccess )
        pSink->emit(*rEmitter,*m_pVisitorFactory);

    return bSuccess;
}

bool PDFIRawAdaptor::odfConvert( const OUString&                          rURL,
                                 const uno::Reference<io::XOutputStream>&      xOutput,
                                 const uno::Reference<task::XStatusIndicator>& xStatus )
{
    XmlEmitterSharedPtr pEmitter = createOdfEmitter(xOutput);
    const bool bSuccess = parse(uno::Reference<io::XInputStream>(),
                                uno::Reference<task::XInteractionHandler>(),
                                OUString(),
                                xStatus,pEmitter,rURL, u""_ustr);

    // tell input stream that it is no longer needed
    xOutput->closeOutput();

    return bSuccess;
}

// XImportFilter
sal_Bool SAL_CALL PDFIRawAdaptor::importer( const uno::Sequence< beans::PropertyValue >&        rSourceData,
                                            const uno::Reference< xml::sax::XDocumentHandler >& rHdl,
                                            const uno::Sequence< OUString >&               /*rUserData*/ )
{
    // get the InputStream carrying the PDF content
    uno::Reference< io::XInputStream > xInput;
    uno::Reference< task::XStatusIndicator > xStatus;
    uno::Reference< task::XInteractionHandler > xInteractionHandler;
    OUString aURL;
    OUString aPwd;
    OUString aFilterOptions;
    OUString aCommands, aBinary;
    bool bInterruptible = false;
#if HAVE_FEATURE_LOONGOFFICE_PDF_FAST
    sal_Int64 aCancelContext = 0;
#endif
    for( const beans::PropertyValue& rAttrib : rSourceData )
    {
        SAL_INFO("sdext.pdfimport", "importer Attrib: " << rAttrib.Name );
        if ( rAttrib.Name == "InputStream" )
            rAttrib.Value >>= xInput;
        else if ( rAttrib.Name == "URL" )
            rAttrib.Value >>= aURL;
        else if ( rAttrib.Name == "StatusIndicator" )
            rAttrib.Value >>= xStatus;
        else if ( rAttrib.Name == "InteractionHandler" )
            rAttrib.Value >>= xInteractionHandler;
        else if ( rAttrib.Name == "Password" )
            rAttrib.Value >>= aPwd;
        else if ( rAttrib.Name == "FilterOptions" )
            rAttrib.Value >>= aFilterOptions;
#if HAVE_FEATURE_LOONGOFFICE_PDF_FAST
        else if (rAttrib.Name == "LoongOfficePdfCommands")
            rAttrib.Value >>= aCommands;
        else if (rAttrib.Name == "LoongOfficePdfBinary")
            rAttrib.Value >>= aBinary;
        else if (rAttrib.Name == "LoongOfficePdfInterruptible")
            rAttrib.Value >>= bInterruptible;
        else if (rAttrib.Name == "LoongOfficePdfCancelContext")
            rAttrib.Value >>= aCancelContext;
#endif
    }
    if (!xInput.is() && aCommands.isEmpty())
        return false;

    bool bSuccess;
#if HAVE_FEATURE_LOONGOFFICE_PDF_FAST
    // Only the private recorded replay may pause when its task token is
    // invalidated; the ordinary import paths keep atomic emission.
    if (bInterruptible && !aCommands.isEmpty() && m_pVisitorFactory)
    {
        const auto* pControl = aCancelContext
                                   ? reinterpret_cast<const pdffast::EditTaskControl*>(
                                         static_cast<intptr_t>(aCancelContext))
                                   : nullptr;
        bSuccess = replayRecorded(aCommands, aBinary, xStatus, rHdl, pControl);
    }
    else
#endif
    {
        XmlEmitterSharedPtr pEmitter = createSaxEmitter(rHdl);
        if (!aCommands.isEmpty())
        {
            auto sink = std::make_shared<PDFIProcessor>(xStatus, m_xContext);
#if HAVE_FEATURE_LOONGOFFICE_PDF_FAST
            bSuccess = xpdf_ImportFromRecorded(aCommands, aBinary, sink, m_xContext,
                                               bInterruptible, nullptr);
#else
            bSuccess = xpdf_ImportFromRecorded(aCommands, aBinary, sink, m_xContext,
                                               bInterruptible);
#endif
            if (bSuccess)
                sink->emit(*pEmitter, *m_pVisitorFactory);
        }
        else
            bSuccess = parse(xInput, xInteractionHandler,
                             aPwd, xStatus, pEmitter, aURL, aFilterOptions);
    }

    // tell input stream that it is no longer needed
    if (xInput.is())
    {
        xInput->closeInput();
        xInput.clear();
    }

    return bSuccess;
}

//XImporter
void SAL_CALL PDFIRawAdaptor::setTargetDocument( const uno::Reference< lang::XComponent >& xDocument )
{
    SAL_INFO("sdext.pdfimport", "PDFIAdaptor::setTargetDocument" );
    m_xModel.set( xDocument, uno::UNO_QUERY );
    if( xDocument.is() && ! m_xModel.is() )
        throw lang::IllegalArgumentException();
}

OUString PDFIRawAdaptor::getImplementationName()
{
    return m_implementationName;
}

sal_Bool PDFIRawAdaptor::supportsService(OUString const & ServiceName)
{
    return cppu::supportsService(this, ServiceName);
}

css::uno::Sequence<OUString> PDFIRawAdaptor::getSupportedServiceNames()
{
    return {u"com.sun.star.document.ImportFilter"_ustr};
}



extern "C" SAL_DLLPUBLIC_EXPORT css::uno::XInterface*
sdext_PDFIRawAdaptor_Writer_get_implementation(
    css::uno::XComponentContext* context , css::uno::Sequence<css::uno::Any> const&)
{
    rtl::Reference<pdfi::PDFIRawAdaptor> pAdaptor = new pdfi::PDFIRawAdaptor( u"org.libreoffice.comp.documents.WriterPDFImport"_ustr, context );
    pAdaptor->setTreeVisitorFactory(pdfi::createWriterTreeVisitorFactory());
    pAdaptor->acquire();
    return getXWeak(pAdaptor.get());
}

extern "C" SAL_DLLPUBLIC_EXPORT css::uno::XInterface*
sdext_PDFIRawAdaptor_Draw_get_implementation(
    css::uno::XComponentContext* context , css::uno::Sequence<css::uno::Any> const&)
{
    rtl::Reference<pdfi::PDFIRawAdaptor> pAdaptor = new pdfi::PDFIRawAdaptor( u"org.libreoffice.comp.documents.DrawPDFImport"_ustr, context );
    pAdaptor->setTreeVisitorFactory(pdfi::createDrawTreeVisitorFactory());
    pAdaptor->acquire();
    return getXWeak(pAdaptor.get());
}

extern "C" SAL_DLLPUBLIC_EXPORT css::uno::XInterface*
sdext_PDFIRawAdaptor_Impress_get_implementation(
    css::uno::XComponentContext* context , css::uno::Sequence<css::uno::Any> const&)
{
    rtl::Reference<pdfi::PDFIRawAdaptor> pAdaptor = new pdfi::PDFIRawAdaptor( u"org.libreoffice.comp.documents.ImpressPDFImport"_ustr, context );
    pAdaptor->setTreeVisitorFactory(pdfi::createImpressTreeVisitorFactory());
    pAdaptor->acquire();
    return getXWeak(pAdaptor.get());
}

extern "C" SAL_DLLPUBLIC_EXPORT css::uno::XInterface*
sdext_PDFIHybridAdaptor_get_implementation(
    css::uno::XComponentContext* context , css::uno::Sequence<css::uno::Any> const&)
{
    return cppu::acquire(new pdfi::PDFIHybridAdaptor( context ));
}

}

/* vim:set shiftwidth=4 softtabstop=4 expandtab: */
