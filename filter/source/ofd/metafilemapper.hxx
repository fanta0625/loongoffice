/* This file is part of the LibreOffice project.
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/. */

#pragma once

#include <sal/saldllapi.h>
#include <sal/types.h>

#include <memory>

class GDIMetaFile;

namespace filter::ofd
{
class Package;

/** Maps one recorded page (GDI metafile) into OFD objects.

    The drawing operations of a page come from the module's XRenderable
    implementation, which paints into an output device; recording that device
    into a GDIMetaFile yields the vector drawing operations the OFD package
    needs.  Units of the recording are converted to millimetres using the map
    mode in effect for each action.

    nDPIX and nDPIY are the resolution of the device the page was recorded on.
    VCL computes the thickness and the offsets of the text decorations from the
    font metrics in whole device pixels of that device, so the export needs to
    know it to place underlines and strikeouts the way the recording did; 0
    keeps the historical 300 dpi approximation for callers that only replay a
    metafile. */
class SAL_DLLPUBLIC MetaFileMapper
{
public:
    MetaFileMapper(Package& rPackage, sal_Int32 nPageIndex, double nPageWidthMM,
                   double nPageHeightMM, sal_Int32 nDPIX = 0, sal_Int32 nDPIY = 0);
    ~MetaFileMapper();
    MetaFileMapper(MetaFileMapper const&) = delete;
    MetaFileMapper& operator=(MetaFileMapper const&) = delete;

    /** Maps the whole metafile.  Returns the number of mapped objects. */
    sal_Int32 map(const GDIMetaFile& rMetaFile);

    struct Impl;

private:
    std::unique_ptr<Impl> m_impl;
};
}
