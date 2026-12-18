/* -*- Mode: C++; tab-width: 4; indent-tabs-mode: nil; c-basic-offset: 4 -*- */
/*
 * This file is part of the LibreOffice project.
 *
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 *
 */

#include <pdf/ExternalPDFStreams.hxx>
#include <comphelper/hash.hxx>
#include <sal/log.hxx>

namespace vcl
{
namespace
{
/// Sentinel cached in mpPDFDocument when parsing failed, so a failed parse is
/// remembered without adding a data member to the public ExternalPDFStream.
std::shared_ptr<filter::PDFDocument> const& failedPDFDocument()
{
    static const std::shared_ptr<filter::PDFDocument> s_failed
        = std::make_shared<filter::PDFDocument>();
    return s_failed;
}
}

std::shared_ptr<filter::PDFDocument>& ExternalPDFStream::getPDFDocument()
{
    if (!mpPDFDocument)
    {
        std::unique_ptr<SvStream> aPDFStream = maDataContainer.getAsStream();
        auto pPDFDocument = std::make_shared<filter::PDFDocument>();
        if (!pPDFDocument->ReadWithPossibleFixup(*aPDFStream))
        {
            SAL_WARN("vcl.pdfwriter",
                     "PDFWriterImpl::writeReferenceXObject: reading the PDF document failed");
            mpPDFDocument = failedPDFDocument();
        }
        else
        {
            mpPDFDocument = std::move(pPDFDocument);
        }
    }
    if (mpPDFDocument == failedPDFDocument())
    {
        static std::shared_ptr<filter::PDFDocument> s_null;
        return s_null;
    }
    return mpPDFDocument;
}

sal_Int32 ExternalPDFStreams::store(BinaryDataContainer const& rDataContainer)
{
    sal_Int32 nIndex = -1;

    std::vector<sal_uInt8> aHash = comphelper::Hash::calculateHash(
        rDataContainer.getData(), rDataContainer.getSize(), comphelper::HashType::SHA1);

    auto it = maStreamIndexMap.find(aHash);
    if (it == maStreamIndexMap.end())
    {
        auto& rExternalStream = maStreamList.emplace_back();
        rExternalStream.maDataContainer = rDataContainer;
        nIndex = maStreamList.size() - 1;
        maStreamIndexMap.emplace(aHash, nIndex);
    }
    else
    {
        nIndex = it->second;
    }

    return nIndex;
}

ExternalPDFStream& ExternalPDFStreams::get(sal_uInt32 nIndex) { return maStreamList.at(nIndex); }

std::vector<filter::PDFObjectElement*>& ExternalPDFStreams::getPages(sal_Int32 nIndex)
{
    auto it = maPagesCache.find(nIndex);
    if (it == maPagesCache.end())
    {
        std::vector<filter::PDFObjectElement*> aPages;
        auto& rStream = maStreamList.at(static_cast<size_t>(nIndex));
        if (auto& pPDFDocument = rStream.getPDFDocument())
            aPages = pPDFDocument->GetPages();
        it = maPagesCache.emplace(nIndex, std::move(aPages)).first;
    }
    return it->second;
}
}

/* vim:set shiftwidth=4 softtabstop=4 expandtab: */
