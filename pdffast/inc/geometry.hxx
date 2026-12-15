/* This file is part of the LibreOffice project.
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */
#pragma once
#include <cmath>
#include <cstdint>
#include <tuple>
#include <algorithm>
#include <limits>
#include <optional>

namespace pdffast
{
// Shared raster limits. A regular zoom tile keeps its 1024 px edge bound;
// the zoom-independent full-page preview is allowed the taller 1536 px edge
// used by viewpolicy::pagePreview, but still has a bounded pixel budget.
inline constexpr int MaxPageDimension = 1000000;
inline constexpr int MaxTileDimension = 1024;
inline constexpr int PagePreviewWidth = 768;
inline constexpr int PagePreviewHeight = 1536;
inline constexpr int MaxPreviewDimension = PagePreviewHeight;
inline constexpr int MaxThumbnailDimension = 1024;
inline constexpr std::size_t MaxPreviewPixels
    = std::size_t(PagePreviewWidth) * std::size_t(PagePreviewHeight);
// A merged worker region can grow by two gutter pixels; 4 MiB pixels bounds
// the transient PDFium bitmap to 16 MiB independently of the result budget.
inline constexpr std::size_t MaxRenderPixels = 4u * 1024u * 1024u;

struct PageSize
{
    double width = 0;
    double height = 0;
    bool valid() const
    {
        return std::isfinite(width) && std::isfinite(height) && width > 0 && height > 0
               && width <= 1000000 && height <= 1000000;
    }
};

struct TileKey
{
    int page = 0;
    int pageWidth = 0;
    int pageHeight = 0;
    int x = 0;
    int y = 0;
    int width = 0;
    int height = 0;
    auto fields() const { return std::tie(page, pageWidth, pageHeight, x, y, width, height); }
    bool operator<(const TileKey& other) const { return fields() < other.fields(); }
    bool operator==(const TileKey& other) const { return fields() == other.fields(); }
};
// A full-page image has its own size class (the page preview or a sidebar
// thumbnail). It must be distinguished from an ordinary zoom tile before
// applying the 1024 px tile edge bound.
inline bool isFullPageTile(const TileKey& key)
{
    return key.pageWidth > 0 && key.pageHeight > 0 && key.x == 0 && key.y == 0
           && key.width == key.pageWidth && key.height == key.pageHeight;
}
// Returns nullptr for a valid request, otherwise a stable diagnostic reason.
// All checks are overflow-safe and enforce both the edge and memory budgets.
inline const char* tileGeometryError(const TileKey& key)
{
    if (key.page < 0)
        return "negative page index";
    if (key.pageWidth <= 0 || key.pageHeight <= 0 || key.pageWidth > MaxPageDimension
        || key.pageHeight > MaxPageDimension)
        return "page dimensions out of range";
    if (key.x < 0 || key.y < 0 || key.width <= 0 || key.height <= 0)
        return "invalid tile bounds";
    if (key.width > key.pageWidth || key.height > key.pageHeight
        || key.x > key.pageWidth - key.width || key.y > key.pageHeight - key.height)
        return "tile outside the page";
    const bool fullPage = isFullPageTile(key);
    const int maxEdge = fullPage ? MaxPreviewDimension : MaxTileDimension;
    if (key.width > maxEdge || key.height > maxEdge)
        return fullPage ? "full-page preview exceeds maximum edge" : "tile exceeds maximum edge";
    const std::size_t pixels = std::size_t(key.width) * std::size_t(key.height);
    if (fullPage)
    {
        if (pixels > MaxPreviewPixels)
            return "full-page preview exceeds pixel budget";
    }
    else if (pixels > std::size_t(MaxTileDimension) * std::size_t(MaxTileDimension))
        return "tile exceeds pixel budget";
    return nullptr;
}
inline const char* regionGeometryError(const TileKey& key)
{
    if (key.width <= 0 || key.height <= 0 || key.width > 4096 || key.height > 4096)
        return "PDF region dimensions out of range";
    if (std::size_t(key.width) > MaxRenderPixels / std::size_t(key.height))
        return "PDF region exceeds memory budget";
    return nullptr;
}
// Render one extra source pixel at internal tile edges. Adjacent images then
// overlap with real page pixels even when their transforms round differently.
inline TileKey tileWithGutter(const TileKey& tile)
{
    TileKey result = tile;
    const int right = std::min(tile.pageWidth, tile.x + tile.width + 1);
    const int bottom = std::min(tile.pageHeight, tile.y + tile.height + 1);
    result.x = std::max(0, tile.x - 1);
    result.y = std::max(0, tile.y - 1);
    result.width = right - result.x;
    result.height = bottom - result.y;
    return result;
}
// Compare normalized page areas without rounding to screen pixels. Used only
// for old-resolution fallback; adjacent tile boundaries do not overlap.
inline bool fallbackIntersects(const TileKey& old, const TileKey& gap)
{
    if (old.page != gap.page || old.pageWidth <= 0 || old.pageHeight <= 0 || gap.pageWidth <= 0
        || gap.pageHeight <= 0)
        return false;
    return std::int64_t(old.x) * gap.pageWidth < std::int64_t(gap.x + gap.width) * old.pageWidth
           && std::int64_t(gap.x) * old.pageWidth < std::int64_t(old.x + old.width) * gap.pageWidth
           && std::int64_t(old.y) * gap.pageHeight
                  < std::int64_t(gap.y + gap.height) * old.pageHeight
           && std::int64_t(gap.y) * old.pageHeight
                  < std::int64_t(old.y + old.height) * gap.pageHeight;
}

struct Request
{
    int page = 0;
    TileKey tile;
    bool prefetch = false; // Priority only; intentionally excluded from identity.
    bool metadata() const { return tile.width == 0; }
    bool operator<(const Request& other) const
    {
        return std::tie(page, tile) < std::tie(other.page, other.tile);
    }
    bool operator==(const Request& other) const { return page == other.page && tile == other.tile; }
};

// Merge only adjacent rectangles with no holes. Preserve child tile identities
// for demand reuse, upload and LRU accounting; never merge a full-page preview.
inline std::optional<TileKey> mergeRegion(const TileKey& a, const TileKey& b)
{
    if (a.width <= 0 || b.width <= 0 || a.height <= 0 || b.height <= 0 || a.page != b.page
        || a.pageWidth != b.pageWidth || a.pageHeight != b.pageHeight
        || (a.width == a.pageWidth && a.height == a.pageHeight)
        || (b.width == b.pageWidth && b.height == b.pageHeight))
        return {};
    TileKey area = a;
    area.x = std::min(a.x, b.x);
    area.y = std::min(a.y, b.y);
    area.width = std::max(a.x + a.width, b.x + b.width) - area.x;
    area.height = std::max(a.y + a.height, b.y + b.height) - area.y;
    const bool adjacent
        = (a.y == b.y && a.height == b.height && (a.x + a.width == b.x || b.x + b.width == a.x))
          || (a.x == b.x && a.width == b.width && (a.y + a.height == b.y || b.y + b.height == a.y));
    if (!adjacent || area.width > 2048 || area.height > 1024
        || std::int64_t(area.width) * area.height > 1024 * 1024)
        return {};
    return area;
}
}
