/* -*- Mode: C++; tab-width: 4; indent-tabs-mode: nil; c-basic-offset: 4 -*- */
/*
 * This file is part of the LibreOffice project.
 *
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */

#pragma once

#include <sal/types.h>
#include <sal/log.hxx>
#include <vcl/dllapi.h>

#include <map>
#include <vector>
#include <memory>

#include <vcl/filter/pdfdocument.hxx>
#include <vcl/BinaryDataContainer.hxx>

namespace vcl
{
// A external PDF stream, which stores the PDF stream data as byte array.
// This struct is also responsible to parsing the stream as a PDFDocument,
// and store its instance for the life-cycle of the struct, so that it
// reused to avoid unnecessary parsing.
struct VCL_DLLPUBLIC ExternalPDFStream
{
    BinaryDataContainer maDataContainer;
    std::shared_ptr<filter::PDFDocument> mpPDFDocument;
    /// Whether parsing mpPDFDocument was already attempted.  The source data
    /// never changes, so after a failed parse the empty document is cached as
    /// well; otherwise every reused page would parse the whole sequence again
    /// and only then fall back to its replacement bitmap.
    bool mbPDFDocumentRead = false;
    std::map<sal_Int32, sal_Int32> maCopiedResources;
    std::vector<filter::PDFObjectElement*> maPages;
    bool mbPagesRead = false;

    std::map<sal_Int32, sal_Int32>& getCopiedResources() { return maCopiedResources; }

    std::shared_ptr<filter::PDFDocument>& getPDFDocument()
    {
        if (!mbPDFDocumentRead)
        {
            mbPDFDocumentRead = true;
            std::unique_ptr<SvStream> aPDFStream = maDataContainer.getAsStream();
            auto pPDFDocument = std::make_shared<filter::PDFDocument>();
            if (!pPDFDocument->ReadWithPossibleFixup(*aPDFStream))
            {
                SAL_WARN("vcl.pdfwriter",
                         "PDFWriterImpl::writeReferenceXObject: reading the PDF document failed");
            }
            else
            {
                mpPDFDocument = std::move(pPDFDocument);
            }
        }
        return mpPDFDocument;
    }

    /// Pages of the source document, parsed on first use and then cached.
    /// PDFDocument::GetPages() walks the page tree on every call, and both the
    /// embedding pre-check and the actual embedding need it for every reused
    /// page, so without the cache printing N pages is O(N^2) page tree walks.
    /// The returned pointers stay valid for the lifetime of this stream.
    std::vector<filter::PDFObjectElement*>& getPages()
    {
        if (!mbPagesRead)
        {
            // Mark the attempt even for a failed parse: the source data is
            // immutable, so the empty list is the final answer and later pages
            // fall back to their replacement bitmap without parsing again.
            mbPagesRead = true;
            if (auto& pPDFDocument = getPDFDocument())
                maPages = pPDFDocument->GetPages();
        }
        return maPages;
    }
};

// Class to manage external PDF streams, for the de-duplication purpose.
class ExternalPDFStreams
{
private:
    std::map<std::vector<sal_uInt8>, sal_Int32> maStreamIndexMap;
    std::vector<ExternalPDFStream> maStreamList;

public:
    ExternalPDFStreams() {}

    sal_Int32 store(BinaryDataContainer const& rDataContainer);

    ExternalPDFStream& get(sal_uInt32 nIndex);
};
}

/* vim:set shiftwidth=4 softtabstop=4 expandtab: */
