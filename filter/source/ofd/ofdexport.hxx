/* This file is part of the LibreOffice project.
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/. */

#pragma once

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
class ExportFilter final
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

private:
    bool exportDocument(const css::uno::Sequence<css::beans::PropertyValue>& rDescriptor);

    css::uno::Reference<css::uno::XComponentContext> mxContext;
    css::uno::Reference<css::lang::XComponent> mxDocument;
    std::atomic<bool> mbCancelled{ false };
};
}
