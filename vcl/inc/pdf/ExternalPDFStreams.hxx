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
    std::map<sal_Int32, sal_Int32> maCopiedResources;

    std::map<sal_Int32, sal_Int32>& getCopiedResources() { return maCopiedResources; }

    /// Parses the stream on first use and caches the result, including a failed
    /// parse, for the life-cycle of the stream.
    std::shared_ptr<filter::PDFDocument>& getPDFDocument();
};

// Class to manage external PDF streams, for the de-duplication purpose.
class ExternalPDFStreams
{
private:
    std::map<std::vector<sal_uInt8>, sal_Int32> maStreamIndexMap;
    std::vector<ExternalPDFStream> maStreamList;
    /// Pages of each source document, parsed on first use and then cached.
    /// PDFDocument::GetPages() walks the page tree on every call, and both the
    /// embedding pre-check and the actual embedding need it for every reused
    /// page, so without the cache printing N pages is O(N^2) page tree walks.
    /// Kept outside ExternalPDFStream so its public layout stays ABI-compatible.
    std::map<sal_Int32, std::vector<filter::PDFObjectElement*>> maPagesCache;

public:
    ExternalPDFStreams() {}

    sal_Int32 store(BinaryDataContainer const& rDataContainer);

    ExternalPDFStream& get(sal_uInt32 nIndex);

    /// Pages of the source document at nIndex, parsed and cached on first use.
    /// The returned pointers stay valid for the lifetime of this collection.
    std::vector<filter::PDFObjectElement*>& getPages(sal_Int32 nIndex);
};
}

/* vim:set shiftwidth=4 softtabstop=4 expandtab: */
