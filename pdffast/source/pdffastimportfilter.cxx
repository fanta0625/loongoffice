/* This file is part of the LibreOffice project.
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#include <sal/config.h>

#include <PdfImportHelper.hxx>

#include <com/sun/star/beans/PropertyValue.hpp>
#include <com/sun/star/document/XFilter.hpp>
#include <com/sun/star/document/XImporter.hpp>
#include <com/sun/star/lang/XComponent.hpp>
#include <com/sun/star/lang/XServiceInfo.hpp>
#include <com/sun/star/uno/XComponentContext.hpp>

#include <comphelper/lok.hxx>
#include <vcl/svapp.hxx>

#include <cppuhelper/implbase.hxx>
#include <cppuhelper/supportsservice.hxx>
#include <rtl/ustring.hxx>
#include <sal/log.hxx>

namespace
{
using css::beans::PropertyValue;
using css::document::XFilter;
using css::document::XImporter;
using css::lang::XComponent;
using css::lang::XServiceInfo;
using css::uno::Reference;
using css::uno::Sequence;
using css::uno::XComponentContext;
using css::uno::XInterface;

class PdfFastImportFilter final
    : public cppu::WeakImplHelper<XFilter, XImporter, XServiceInfo>
{
    Reference<XComponent> m_xTarget;

public:
    explicit PdfFastImportFilter(const Reference<XComponentContext>&) {}

    // XImporter
    void SAL_CALL setTargetDocument(const Reference<XComponent>& xDocument) override
    {
        m_xTarget = xDocument;
    }

    // XFilter
    sal_Bool SAL_CALL filter(const Sequence<PropertyValue>& rDescriptor) override
    {
        OUString aUrl;
        bool bReadOnly = true;
        bool bProbe = false;
        bool bEditMode = false;
        bool bHasEditMode = false;
        bool bQueryEditReady = false;
        sal_Int32 nExpectedPageCount = -1;

        for (const auto& rProperty : rDescriptor)
        {
            if (rProperty.Name == "URL")
                rProperty.Value >>= aUrl;
            else if (rProperty.Name == "ReadOnly")
                rProperty.Value >>= bReadOnly;
            else if (rProperty.Name == "ExpectedPageCount")
                rProperty.Value >>= nExpectedPageCount;
            else if (rProperty.Name == "Probe")
                rProperty.Value >>= bProbe;
            else if (rProperty.Name == "EditMode")
            {
                rProperty.Value >>= bEditMode;
                bHasEditMode = true;
            }
            else if (rProperty.Name == "EditReady")
                bQueryEditReady = true;
        }

        if (bProbe)
        {
            return m_xTarget.is() && !Application::IsHeadlessModeEnabled()
                   && !comphelper::LibreOfficeKit::isActive();
        }

        if (bHasEditMode)
        {
            OUString aError;
            const bool bChanged = sd::SetPdfFastEditMode(m_xTarget, bEditMode, aError);
            if (!bChanged)
                SAL_WARN("pdffast", "SetPdfFastEditMode failed: " << aError);
            return bChanged;
        }

        if (bQueryEditReady)
        {
            bool bReady = false;
            OUString aError;
            if (!sd::IsPdfFastEditReady(m_xTarget, bReady, aError))
                SAL_WARN("pdffast", "IsPdfFastEditReady failed: " << aError);
            return bReady;
        }

        if (!m_xTarget.is() || aUrl.isEmpty())
        {
            SAL_WARN("pdffast",
                     "PdfFastImportFilter requires a target document and URL");
            return false;
        }

        OUString aError;
        const bool bImported = sd::ImportPdfIntoDrawDocument(
            m_xTarget, aUrl, bReadOnly, nExpectedPageCount, aError);
        if (!bImported)
        {
            SAL_WARN("pdffast", "PdfFastImportFilter failed: " << aError);
            return false;
        }
        return true;
    }

    void SAL_CALL cancel() override {}

    // XServiceInfo
    OUString SAL_CALL getImplementationName() override
    {
        return u"org.loongoffice.comp.PdfFastImportFilter"_ustr;
    }

    sal_Bool SAL_CALL supportsService(const OUString& rServiceName) override
    {
        return cppu::supportsService(this, rServiceName);
    }

    Sequence<OUString> SAL_CALL getSupportedServiceNames() override
    {
        return { u"org.loongoffice.ofd.PdfFastImportFilter"_ustr };
    }
};
}

extern "C" SAL_DLLPUBLIC_EXPORT XInterface*
pdffast_PdfFastImportFilter_get_implementation(XComponentContext* pContext,
                                                const Sequence<css::uno::Any>&)
{
    return cppu::acquire(new PdfFastImportFilter(pContext));
}

/* vim:set shiftwidth=4 softtabstop=4 expandtab: */
