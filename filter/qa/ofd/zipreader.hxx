/* -*- Mode: C++; tab-width: 4; indent-tabs-mode: nil; c-basic-offset: 4 -*- */
/*
 * This file is part of the LibreOffice project.
 *
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 */

#pragma once

#include <rtl/ustring.hxx>
#include <tools/stream.hxx>

#include <zlib.h>

#include <string>
#include <string_view>
#include <vector>

/// Minimal ZIP reader and XML helpers for the OFD packages of the export tests.
namespace ofdtest
{
inline bool readAll(const OUString& rURL, std::string& rContent)
{
    SvFileStream aStream(rURL, StreamMode::READ);
    if (!aStream.IsOpen())
        return false;
    const sal_uInt64 nSize = aStream.remainingSize();
    rContent.resize(nSize);
    return nSize == 0 || aStream.ReadBytes(rContent.data(), nSize) == nSize;
}

inline sal_uInt16 read16(const std::string& rZip, size_t nPos)
{
    return sal_uInt16(sal_uInt8(rZip[nPos])) | (sal_uInt16(sal_uInt8(rZip[nPos + 1])) << 8);
}

inline sal_uInt32 read32(const std::string& rZip, size_t nPos)
{
    return sal_uInt32(read16(rZip, nPos)) | (sal_uInt32(read16(rZip, nPos + 2)) << 16);
}

inline std::string inflateRaw(std::string_view rData)
{
    z_stream aStream{};
    if (inflateInit2(&aStream, -MAX_WBITS) != Z_OK)
        return {};
    std::string aResult;
    aResult.resize(rData.size() * 4 + 1024);
    aStream.next_in = reinterpret_cast<Bytef*>(const_cast<char*>(rData.data()));
    aStream.avail_in = rData.size();
    for (;;)
    {
        aStream.next_out = reinterpret_cast<Bytef*>(aResult.data() + aStream.total_out);
        aStream.avail_out = aResult.size() - aStream.total_out;
        const int nStatus = inflate(&aStream, Z_NO_FLUSH);
        if (nStatus == Z_STREAM_END)
        {
            aResult.resize(aStream.total_out);
            break;
        }
        if (nStatus != Z_OK && nStatus != Z_BUF_ERROR)
        {
            aResult.clear();
            break;
        }
        if (aStream.avail_out == 0)
            aResult.resize(aResult.size() * 2);
        else if (nStatus == Z_BUF_ERROR)
            break;
    }
    inflateEnd(&aStream);
    return aResult;
}

/// Reads one entry of the package (entries are stored or deflated).
inline bool readEntry(const std::string& rZip, std::string_view rName, std::string& rContent)
{
    size_t nPos = 0;
    while ((nPos = rZip.find("PK\x03\x04", nPos)) != std::string::npos)
    {
        const sal_uInt16 nMethod = read16(rZip, nPos + 8);
        const sal_uInt32 nCompressed = read32(rZip, nPos + 18);
        const sal_uInt16 nNameLength = read16(rZip, nPos + 26);
        const sal_uInt16 nExtraLength = read16(rZip, nPos + 28);
        const std::string_view aName(rZip.data() + nPos + 30, nNameLength);
        const size_t nData = nPos + 30 + nNameLength + nExtraLength;
        if (aName == rName)
        {
            const std::string_view aStored(rZip.data() + nData, nCompressed);
            rContent = nMethod == 0 ? std::string(aStored) : inflateRaw(aStored);
            return true;
        }
        nPos = nData + nCompressed;
    }
    return false;
}

inline std::string readPage(const std::string& rZip, sal_Int32 nPage)
{
    std::string aContent;
    readEntry(rZip, "Doc_0/Pages/Page_" + std::to_string(nPage) + "/Content.xml", aContent);
    return aContent;
}

/// Text content of the first ofd: element with the given name, empty when the
/// part does not contain the element.
inline std::string elementText(const std::string& rXml, std::string_view rName)
{
    const std::string aOpen = "<ofd:" + std::string(rName) + ">";
    const size_t nStart = rXml.find(aOpen);
    if (nStart == std::string::npos)
        return {};
    const size_t nText = nStart + aOpen.size();
    const size_t nEnd = rXml.find("</ofd:" + std::string(rName) + ">", nText);
    if (nEnd == std::string::npos)
        return {};
    return rXml.substr(nText, nEnd - nText);
}

/// Text content of every ofd: element with the given name, in document order.
/// The exact element name is matched, so "Keyword" does not find "Keywords".
inline std::vector<std::string> elementTexts(const std::string& rXml, std::string_view rName)
{
    const std::string aOpen = "<ofd:" + std::string(rName) + ">";
    const std::string aClose = "</ofd:" + std::string(rName) + ">";
    std::vector<std::string> aResult;
    for (size_t nPos = rXml.find(aOpen); nPos != std::string::npos;)
    {
        const size_t nText = nPos + aOpen.size();
        const size_t nEnd = rXml.find(aClose, nText);
        if (nEnd == std::string::npos)
            break;
        aResult.push_back(rXml.substr(nText, nEnd - nText));
        nPos = rXml.find(aOpen, nEnd + aClose.size());
    }
    return aResult;
}

/// A DocID is the text of a version 3 (MD5 name based) RFC 4122 UUID: 32 lower
/// case hexadecimal digits without the dashes, with the version nibble and the
/// variant bits of a UUID, and never the all zero identifier of an anonymous
/// document.
inline bool isDocId(const std::string& rDocId)
{
    if (rDocId.size() != 32
        || rDocId.find_first_not_of("0123456789abcdef") != std::string::npos)
        return false;
    if (rDocId[12] != '3')
        return false;
    // The RFC 4122 variant is the two high bits 10, so the first character of
    // the fourth UUID group is 8, 9, a or b.
    return rDocId[16] == '8' || rDocId[16] == '9' || rDocId[16] == 'a' || rDocId[16] == 'b';
}
}

/* vim:set shiftwidth=4 softtabstop=4 expandtab: */
