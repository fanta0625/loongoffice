/* This file is part of the LibreOffice project.
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */
#pragma once

#include <config_features.h>

#if HAVE_FEATURE_LOONGOFFICE_PDF_FAST

#include <sddllapi.h>
#include <rtl/ustring.hxx>
#include <com/sun/star/lang/XComponent.hpp>

namespace sd
{
/** Imports a PDF into an empty Draw document and attaches PDF Fast.
 *
 * The target must be a Draw document with exactly one empty standard page.
 * The import is intentionally synchronous and must run on the main thread.
 * On success the document contains one PDF graphic per page and, when the
 * desktop PDF Fast path is available, owns a PdfFastDocument.
 */
SD_DLLPUBLIC bool ImportPdfIntoDrawDocument(
    const css::uno::Reference<css::lang::XComponent>& xDocument,
    const OUString& rPdfUrl, bool bReadOnly, sal_Int32 nExpectedPageCount,
    OUString& rError);

/** Enters or leaves the deferred PDF Fast edit mode for an attached document. */
SD_DLLPUBLIC bool SetPdfFastEditMode(
    const css::uno::Reference<css::lang::XComponent>& xDocument, bool bEditMode,
    OUString& rError);

/** Returns whether the current PDF Fast page finished its deferred conversion. */
SD_DLLPUBLIC bool IsPdfFastEditReady(
    const css::uno::Reference<css::lang::XComponent>& xDocument, bool& rReady,
    OUString& rError);
}

#endif
