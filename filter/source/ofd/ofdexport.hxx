/* This file is part of the LibreOffice project.
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/. */

#pragma once

#include <sal/saldllapi.h>

#include <com/sun/star/document/XExporter.hpp>
#include <com/sun/star/document/XFilter.hpp>
#include <com/sun/star/lang/XComponent.hpp>
#include <com/sun/star/lang/XInitialization.hpp>
#include <com/sun/star/lang/XServiceInfo.hpp>
#include <com/sun/star/task/XStatusIndicator.hpp>
#include <com/sun/star/task/XInteractionHandler.hpp>
#include <com/sun/star/task/XStatusIndicator.hpp>
#include <com/sun/star/uno/XComponentContext.hpp>
#include <cppuhelper/implbase.hxx>

#include <atomic>

namespace filter::ofd
{
/** Exports a document to OFD through its XRenderable pages.

    Every page is drawn into a recording device, and the recorded drawing
    operations are mapped to OFD objects by the shared writer.  The filter works
    for every module that implements com.sun.star.drawing.XRenderable, which is
    the same pagination interface the PDF export uses. */
class SAL_DLLPUBLIC ExportFilter final
    : public cppu::WeakImplHelper<css::document::XFilter, css::document::XExporter,
                                   css::lang::XInitialization, css::lang::XServiceInfo>
{
public:
    explicit ExportFilter(css::uno::Reference<css::uno::XComponentContext> xContext);
    ~ExportFilter() override;

    // XFilter
    sal_Bool SAL_CALL filter(const css::uno::Sequence<css::beans::PropertyValue>& rDescriptor) override;
    void SAL_CALL cancel() override;

    // XExporter
    void SAL_CALL setSourceDocument(const css::uno::Reference<css::lang::XComponent>& xDocument) override;

    // XInitialization
    void SAL_CALL initialize(const css::uno::Sequence<css::uno::Any>& rArguments) override;

    // XServiceInfo
    OUString SAL_CALL getImplementationName() override;
    sal_Bool SAL_CALL supportsService(const OUString& rServiceName) override;
    css::uno::Sequence<OUString> SAL_CALL getSupportedServiceNames() override;

    /** Stage of the last failed export.  One of "arguments", "document",
        "page-count", "page-geometry", "page-render", "package", "cancel" or
        "delivery"; empty before the first export and after a successful one. */
    const OUString& getFailureStage() const { return maFailureStage; }
    /** 1-based number of the page the failure belongs to, 0 when no page was
        involved yet. */
    sal_Int32 getFailurePage() const { return mnFailurePage; }
    /** Original error message of the last failed export. */
    const OUString& getFailureMessage() const { return maFailureMessage; }

private:
    bool exportDocument(const css::uno::Sequence<css::beans::PropertyValue>& rDescriptor);

    /** Records one failure and returns false, so that callers can
        <code>return fail(...)</code>. */
    bool fail(std::u16string_view rStage, sal_Int32 nPage, const OUString& rMessage);

    css::uno::Reference<css::uno::XComponentContext> mxContext;
    css::uno::Reference<css::lang::XComponent> mxDocument;
    std::atomic<bool> mbCancelled{ false };
    OUString maFailureStage;
    sal_Int32 mnFailurePage = 0;
    OUString maFailureMessage;
};
}
