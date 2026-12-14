/* This file is part of the LibreOffice project.
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/. */

#include <sdoffilter.hxx>
#include <OfdFastDocument.hxx>
#include <ofdsdk.hxx>

#include <drawdoc.hxx>
#include <sdpage.hxx>
#include <basegfx/matrix/b2dhommatrixtools.hxx>
#include <basegfx/range/b2drange.hxx>
#include <basegfx/vector/b2dvector.hxx>
#include <comphelper/scopeguard.hxx>
#include <drawinglayer/geometry/viewinformation2d.hxx>
#include <drawinglayer/primitive2d/Primitive2DVisitor.hxx>
#include <drawinglayer/primitive2d/bitmapprimitive2d.hxx>
#include <drawinglayer/primitive2d/drawinglayer_primitivetypes2d.hxx>
#include <rtl/string.hxx>
#include <sal/log.hxx>
#include <sfx2/docfile.hxx>
#include <svx/sdr/contact/objectcontact.hxx>
#include <svx/sdr/contact/viewcontactofsdrobj.hxx>
#include <svx/sdr/contact/viewobjectcontactofsdrobj.hxx>
#include <svx/svdorect.hxx>
#include <tools/stream.hxx>
#include <vcl/bitmap.hxx>
#include <vcl/BinaryDataContainer.hxx>
#include <vcl/graph.hxx>
#include <vcl/timer.hxx>
#include <vcl/vectorgraphicdata.hxx>
#include <vcl/BitmapWriteAccess.hxx>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <cstdlib>
#include <list>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <thread>
#include <vector>

namespace
{
class OfdSource
{
    ofd_document* mDocument = nullptr;

    struct Key
    {
        int Page, Width, Height, X, Y, Factor;
        auto operator<=>(const Key&) const = default;
    };
    struct Tile { Key Index; Bitmap Image; };
    std::mutex mCacheMutex;
    std::list<Tile> mCache;

    using Clock = std::chrono::steady_clock;
    struct Request
    {
        Key Index;
        ofd_rect Region;
        bool Preview;
        Clock::time_point Ready;
    };
    struct Result
    {
        Request Job;
        std::vector<uint32_t> Pixels;
    };
    std::condition_variable mWake;
    std::list<Request> mQueue;
    std::list<Result> mResults;
    std::optional<Request> mActive;
    std::set<Key> mFailures;
    ofd_cancel_token* mActiveCancel = nullptr;
    bool mStopping = false;
    std::thread mWorker;
    Timer mDelivery{ "OFD tile delivery" };
    std::vector<std::pair<int, SdrObject*>> mObjects;

    DECL_LINK(Deliver, Timer*, void);

    Bitmap cached(const Key& key)
    {
        auto it = std::find_if(mCache.begin(), mCache.end(),
                               [&key](const Tile& entry) { return entry.Index == key; });
        if (it == mCache.end())
            return {};
        mCache.splice(mCache.begin(), mCache, it);
        return mCache.front().Image;
    }

    void store(const Key& key, Bitmap image)
    {
        if (!cached(key).IsEmpty())
            return;
        mCache.push_front({key, std::move(image)});
        if (mCache.size() > 64)
            mCache.pop_back();
    }


public:
    static constexpr int TileSize = 512;
    static constexpr int PreviewSize = 1024;
    std::vector<Size> PageSizes;

    // Optional supersampling of the bitmap tiles. The engine rasterizes at
    // `factor` times the device resolution and the result is filtered back down
    // with a box filter that preserves the contrast of thin dark features, which
    // keeps hairline strokes and the smallest glyphs visible: the engine's
    // one-pixel minimum line width ends up as a fraction of a device pixel
    // instead of a full one. Values above 4 are pointless, 1 disables it.
    static int supersampleFactor()
    {
        static const int factor = [] {
            const char* text = std::getenv("LO_OFD_TILE_SUPERSAMPLE");
            if (!text || !*text)
                return 2;
            return std::clamp(int(std::strtol(text, nullptr, 10)), 1, 4);
        }();
        return factor;
    }

    ~OfdSource()
    {
        mDelivery.Stop();
        if (mWorker.joinable())
        {
            {
                std::lock_guard guard(mCacheMutex);
                mStopping = true;
                if (mActiveCancel)
                    sd::ofd::api().cancel_request(mActiveCancel);
            }
            mWake.notify_one();
            mWorker.join();
        }
        if (mDocument)
            sd::ofd::api().close_document(mDocument);
    }

    bool open(const OUString& path)
    {
        const auto& api = sd::ofd::api();
        if (!api.ready)
            return false;
        if (auto status = api.open_file(OUStringToOString(path, RTL_TEXTENCODING_UTF8).getStr(),
                                        &mDocument))
        {
            SAL_WARN("sd.ofd", "Unable to open OFD, status " << status << ": "
                                                              << sd::ofd::statusString(status));
            return false;
        }

        const auto count = api.page_count(mDocument);
        if (count < 1 || count > 16000)
            return false;
        PageSizes.reserve(count);
        for (int32_t index = 0; index < count; ++index)
        {
            ofd_page* page = nullptr;
            if (api.load_page(mDocument, index, &page))
                return false;
            double width = 0;
            double height = 0;
            const auto status = api.page_size(page, &width, &height);
            api.close_page(page);
            if (status || !std::isfinite(width) || !std::isfinite(height)
                || width <= 0 || height <= 0 || width > 100000 || height > 100000)
                return false;
            PageSizes.emplace_back(std::max(1L, std::lround(width * 100)),
                                   std::max(1L, std::lround(height * 100)));
        }
        mDelivery.SetTimeout(24);
        mDelivery.SetInvokeHandler(LINK(this, OfdSource, Deliver));
        mWorker = std::thread([this] { work(); });
        return true;
    }

    void attach(int index, SdrObject* object) { mObjects.emplace_back(index, object); }

    void detach(SdrObject* object)
    {
        std::erase_if(mObjects, [object](const auto& entry) { return entry.second == object; });
    }

    void requestViewport(int page, int width, int height, const std::vector<ofd_rect>& regions)
    {
        std::lock_guard guard(mCacheMutex);
        const auto wanted = [&](const Request& job) {
            return job.Preview || (job.Index.Page == page && job.Index.Width == width
                && job.Index.Height == height && std::ranges::any_of(regions, [&](const auto& rect) {
                    return rect.x == job.Region.x && rect.y == job.Region.y;
                }));
        };
        mQueue.remove_if([&](const Request& job) { return !wanted(job); });
        mResults.remove_if([&](const Result& result) { return !wanted(result.Job); });
        if (mActive && !wanted(*mActive) && mActiveCancel)
        {
            sd::ofd::api().cancel_request(mActiveCancel);
            mActive.reset();
        }
    }

    Graphic printGraphic(int index, sal_Int32 fallbackDpiX, sal_Int32 fallbackDpiY)
    {
        const auto& api = sd::ofd::api();
        ofd_page* page = nullptr;
        if (!api.write_pdf_page || api.load_page(mDocument, index, &page))
            return {};
        comphelper::ScopeGuard close([&] { api.close_page(page); });
        SvMemoryStream stream;
        const auto write = [](void* user, const unsigned char* bytes, size_t length) -> int32_t {
            constexpr sal_uInt64 limit = 128 * 1024 * 1024;
            auto& output = *static_cast<SvMemoryStream*>(user);
            if (length > limit || output.Tell() > limit - length)
                return 1;
            return output.WriteBytes(bytes, length) == length ? 0 : 1;
        };
        uint32_t warnings = 0;
        const auto status = api.write_pdf_page(page, fallbackDpiX, fallbackDpiY, write, &stream,
                                              &warnings, nullptr, nullptr, nullptr);
        const auto length = stream.Tell();
        if (status || stream.GetError() || !length)
        {
            SAL_WARN("sd.ofd", "Unable to create vector print page " << index + 1
                                                                     << ", status " << status);
            return {};
        }
        if (warnings)
            SAL_INFO("sd.ofd", "Vector print page " << index + 1 << ", warnings " << warnings);
        stream.Seek(0);
        Graphic graphic(std::make_shared<VectorGraphicData>(
            BinaryDataContainer(stream, length), VectorGraphicDataType::Pdf, 0));
        graphic.SetPrefMapMode(MapMode(MapUnit::Map100thMM));
        graphic.SetPrefSize(PageSizes[index]);
        return graphic;
    }

    Bitmap printTile(int index, int width, int height, const ofd_rect& rect)
    {
        const Key key{index, width, height, rect.x, rect.y, 1};
        return makeBitmap(rect, render(key, rect, nullptr));
    }

    Bitmap tile(int index, int width, int height, const ofd_rect& rect, bool async, bool preview,
                int factor)
    {
        const Key key{index, width, height, rect.x, rect.y, std::clamp(factor, 1, 4)};
        {
            std::lock_guard guard(mCacheMutex);
            Bitmap image = cached(key);
            if (!image.IsEmpty())
                return image;
            if (async)
            {
                if (!mFailures.contains(key)
                    && !(mActive && mActive->Index == key)
                    && std::ranges::none_of(mQueue, [&](const auto& request) { return request.Index == key; })
                    && std::ranges::none_of(mResults, [&](const auto& result) { return result.Job.Index == key; })
                    && mQueue.size() < 96)
                {
                    const auto ready = Clock::now() + std::chrono::milliseconds(preview ? 0 : 90);
                    if (preview)
                        mQueue.push_front({key, rect, true, ready});
                    else
                        mQueue.push_back({key, rect, false, ready});
                    mWake.notify_one();
                }
                if (!mDelivery.IsActive() && (!mQueue.empty() || mActive || !mResults.empty()))
                    mDelivery.Start();
                return {};
            }
        }
        Bitmap image = makeBitmap(rect, render(key, rect, nullptr));
        if (!image.IsEmpty())
        {
            std::lock_guard guard(mCacheMutex);
            store(key, image);
        }
        return image;
    }

private:
    void work()
    {
        std::unique_lock lock(mCacheMutex);
        while (!mStopping)
        {
            if (mQueue.empty())
            {
                mWake.wait(lock);
                continue;
            }
            const auto ready = mQueue.front().Ready;
            if (Clock::now() < ready)
            {
                mWake.wait_until(lock, ready);
                continue;
            }
            auto job = mQueue.front();
            mQueue.pop_front();
            ofd_cancel_token* cancel = nullptr;
            sd::ofd::api().cancel_create(&cancel);
            mActive = job;
            mActiveCancel = cancel;
            lock.unlock();
            std::vector<uint32_t> pixels;
            try
            {
                pixels = render(job.Index, job.Region, cancel);
            }
            catch (const std::exception& error)
            {
                SAL_WARN("sd.ofd", "Tile rendering failed: " << error.what());
            }
            lock.lock();
            if (cancel)
                sd::ofd::api().cancel_destroy(cancel);
            mActiveCancel = nullptr;
            if (!mStopping && mActive)
            {
                if (pixels.empty())
                {
                    if (mFailures.size() >= 64)
                        mFailures.clear();
                    mFailures.insert(job.Index);
                }
                else
                    mResults.push_back({job, std::move(pixels)});
            }
            mActive.reset();
        }
    }

    std::vector<uint32_t> render(const Key& key, const ofd_rect& rect,
                                 const ofd_cancel_token* cancel)
    {
        const auto& api = sd::ofd::api();
        const auto [index, width, height, x, y, factor] = key;
        ofd_page* page = nullptr;
        if (api.load_page(mDocument, index, &page))
            return {};
        comphelper::ScopeGuard close([&] { api.close_page(page); });
        double mmWidth = 0;
        double mmHeight = 0;
        if (api.page_size(page, &mmWidth, &mmHeight))
            return {};
        ofd_matrix matrix{width / mmWidth, 0, 0, height / mmHeight, 0, 0};

        // Render above the device resolution and box-filter back down. The
        // engine keeps a one-device-pixel minimum line width, so an unresampled
        // tile draws every hairline and the smallest glyphs with a full pixel;
        // filtering the extra pixels down keeps that detail instead.
        ofd_rect target = rect;
        if (factor > 1)
        {
            matrix = ofd_matrix{width * factor / mmWidth, 0, 0, height * factor / mmHeight, 0, 0};
            target = ofd_rect{rect.x * factor, rect.y * factor, rect.width * factor,
                              rect.height * factor};
        }
        std::vector<uint32_t> pixels(size_t(target.width) * target.height);
        const int32_t stride = target.width * sizeof(uint32_t);
        const size_t length = pixels.size() * sizeof(uint32_t);
        const auto status = cancel
            ? api.render_region_ex(page, &matrix, &target, pixels.data(), length, stride, 0xffffffff,
                                  nullptr, cancel, nullptr, nullptr)
            : api.render_region(page, &matrix, &target, pixels.data(), length, stride, 0xffffffff,
                                nullptr);
        if (status)
            return {};
        SAL_INFO("sd.ofd", "Page " << index << " raster " << width << 'x' << height << " tile "
                                    << x << ',' << y << ' ' << rect.width << 'x' << rect.height
                                    << " supersample " << factor);
        return downsample(pixels, rect.width, rect.height, factor);
    }

    // Box filter over `factor` x `factor` blocks. The engine paints an opaque
    // background, so a plain channel average is exact for photographs. It also
    // washes out a one-device-pixel stroke that was rendered at `factor` times
    // the device resolution: a black line covering one of four samples becomes
    // 25% grey. The reader therefore keeps the contrast of a thin dark feature
    // on a light background by pushing the average towards the darkest sample.
    // The correction is limited by the feature's coverage, and mostly dark
    // blocks keep the plain average, so solid areas and thick stroke interiors
    // are not changed.
    static std::vector<uint32_t> downsample(const std::vector<uint32_t>& source, int width,
                                            int height, int factor)
    {
        if (factor <= 1 || width <= 0 || height <= 0
            || source.size() != size_t(width) * size_t(height) * size_t(factor) * size_t(factor))
            return source;
        std::vector<uint32_t> result(size_t(width) * height);
        const int sourceWidth = width * factor;
        const uint32_t samples = uint32_t(factor) * uint32_t(factor);
        const uint32_t half = samples / 2;
        for (int y = 0; y < height; ++y)
            for (int x = 0; x < width; ++x)
            {
                uint32_t r = 0, g = 0, b = 0;
                uint32_t dark = 0;
                uint32_t maxLum = 0;
                uint32_t darkestLum = 255;
                uint32_t darkest = 0;
                for (int dy = 0; dy < factor; ++dy)
                {
                    const uint32_t* row
                        = &source[size_t(y * factor + dy) * sourceWidth + size_t(x * factor)];
                    for (int dx = 0; dx < factor; ++dx)
                    {
                        const uint32_t rgb = row[dx];
                        const uint32_t cr = (rgb >> 16) & 0xff;
                        const uint32_t cg = (rgb >> 8) & 0xff;
                        const uint32_t cb = rgb & 0xff;
                        r += cr;
                        g += cg;
                        b += cb;
                        const uint32_t lum = (cr * 299 + cg * 587 + cb * 114) / 1000;
                        if (lum < 128)
                            ++dark;
                        if (lum < darkestLum)
                        {
                            darkestLum = lum;
                            darkest = rgb;
                        }
                        if (lum > maxLum)
                            maxLum = lum;
                    }
                }
                // A thin dark feature on a light background is the common case
                // of a stroke or glyph edge. Keep up to three quarters of its
                // distance to the average; blocks that are mostly dark are left
                // to the box filter, so solid areas and thick stroke interiors
                // are not changed. A half-covered block still gets a small push
                // because that is exactly how a one-pixel stroke looks after a
                // 2x supersample. Light text on a dark background is left alone:
                // a mostly covered block is also how a thick dark stroke looks.
                const bool darkFeature = dark * 2 <= samples;
                const uint32_t strength = darkFeature
                    ? std::min(std::max(samples - 2 * dark, samples / 3), samples * 3 / 4)
                    : 0;
                const bool keepContrast = strength && maxLum - darkestLum >= 64
                    && maxLum >= 180;
                const uint32_t target = darkest;
                const auto average = [&](uint32_t sum, uint32_t channel) {
                    const uint32_t value = (sum + half) / samples;
                    if (!keepContrast)
                        return value;
                    const int32_t delta = int32_t(value) - int32_t(channel);
                    const int32_t corrected
                        = int32_t(value) - delta * int32_t(strength) / int32_t(samples);
                    return uint32_t(std::clamp(corrected, int32_t(0), int32_t(255)));
                };
                result[size_t(y) * width + x]
                    = 0xff000000u | (average(r, (target >> 16) & 0xff) << 16)
                      | (average(g, (target >> 8) & 0xff) << 8)
                      | average(b, target & 0xff);
            }
        return result;
    }

    static Bitmap makeBitmap(const ofd_rect& rect, const std::vector<uint32_t>& pixels)
    {
        if (pixels.empty())
            return {};
        Bitmap bitmap(Size(rect.width, rect.height), vcl::PixelFormat::N24_BPP);
        {
            BitmapScopedWriteAccess access(bitmap);
            if (!access)
                return {};
            for (int y = 0; y < rect.height; ++y)
            {
                for (int x = 0; x < rect.width; ++x)
                {
                    auto rgb = pixels[size_t(y) * rect.width + x];
                    access->SetPixel(y, x, BitmapColor((rgb >> 16) & 255, (rgb >> 8) & 255, rgb & 255));
                }
            }
        }
        return bitmap;
    }
};

IMPL_LINK_NOARG(OfdSource, Deliver, Timer*, void)
{
    std::list<Result> results;
    {
        std::lock_guard guard(mCacheMutex);
        // Publish a bounded number of bitmap conversions per UI dispatch.
        for (int i = 0; i < 4 && !mResults.empty(); ++i)
            results.splice(results.end(), mResults, mResults.begin());
        if (!mQueue.empty() || mActive || !mResults.empty())
            mDelivery.Start();
    }
    std::set<int> changed;
    for (const auto& result : results)
    {
        const auto& key = result.Job.Index;
        Bitmap bitmap = makeBitmap(result.Job.Region, result.Pixels);
        if (!bitmap.IsEmpty())
        {
            std::lock_guard guard(mCacheMutex);
            store(key, std::move(bitmap));
            changed.insert(key.Page);
        }
    }
    for (const auto& [index, object] : mObjects)
        if (changed.contains(index))
            object->ActionChanged();
}

constexpr sal_uInt32 OfdPagePrimitiveId = PRIMITIVE2D_ID_RANGE_SD | 250;

class OfdPagePrimitive final : public drawinglayer::primitive2d::BasePrimitive2D
{
    std::shared_ptr<OfdSource> mSource;
    int mIndex;
    basegfx::B2DRange mBounds;
    bool mPrinting;

public:
    OfdPagePrimitive(std::shared_ptr<OfdSource> source, int index, basegfx::B2DRange bounds,
                     bool printing)
        : mSource(std::move(source)), mIndex(index), mBounds(bounds), mPrinting(printing)
    {
    }

    sal_uInt32 getPrimitive2DID() const override { return OfdPagePrimitiveId; }

    bool operator==(const BasePrimitive2D& other) const override
    {
        if (other.getPrimitive2DID() != OfdPagePrimitiveId)
            return false;
        const auto& page = static_cast<const OfdPagePrimitive&>(other);
        return mSource == page.mSource && mIndex == page.mIndex && mBounds == page.mBounds
               && mPrinting == page.mPrinting;
    }

    basegfx::B2DRange getB2DRange(const drawinglayer::geometry::ViewInformation2D&) const override
    {
        return mBounds;
    }

    void get2DDecomposition(drawinglayer::primitive2d::Primitive2DDecompositionVisitor& visitor,
                            const drawinglayer::geometry::ViewInformation2D& view) const override
    {
        auto visible = view.getViewport();
        const bool hasViewport = !visible.isEmpty();
        if (hasViewport)
        {
            auto inverse = view.getObjectTransformation();
            if (!inverse.invert())
                return;
            visible.transform(inverse);
        }
        else
            visible = mBounds;
        visible.intersect(mBounds);
        if (visible.isEmpty() || visible.getWidth() <= 0 || visible.getHeight() <= 0)
            return;

        const auto& transform = view.getObjectToViewTransformation();
        const double pixelWidth = (transform * basegfx::B2DVector(mBounds.getWidth(), 0)).getLength();
        const double pixelHeight = (transform * basegfx::B2DVector(0, mBounds.getHeight())).getLength();
        if (!std::isfinite(pixelWidth) || !std::isfinite(pixelHeight))
            return;

        double scale = std::min(1.0, 131072.0 / std::max({1.0, pixelWidth, pixelHeight}));
        if (mPrinting)
        {
            // Bound the memory held by a recorded print page with unusually
            // large paper or device DPI, even when rendering in tiles.
            constexpr double maxPrintPixels = 64.0 * 1024 * 1024;
            scale = std::min(scale, std::sqrt(maxPrintPixels
                / (std::max(1.0, pixelWidth) * std::max(1.0, pixelHeight))));
        }
        else
        {
            const double visibleWidth = pixelWidth * visible.getWidth() / mBounds.getWidth();
            const double visibleHeight = pixelHeight * visible.getHeight() / mBounds.getHeight();
            const double extentLimit = hasViewport ? 4096.0 : 512.0;
            scale = std::min(scale, extentLimit / std::max({1.0, visibleWidth, visibleHeight}));
        }
        const int width = std::max(1, int(std::ceil(pixelWidth * scale)));
        const int height = std::max(1, int(std::ceil(pixelHeight * scale)));
        const double logicalX = mBounds.getWidth() / width;
        const double logicalY = mBounds.getHeight() / height;
        const int firstX = int((visible.getMinX() - mBounds.getMinX()) / logicalX);
        const int firstY = int((visible.getMinY() - mBounds.getMinY()) / logicalY);
        const int endX = std::min(width, int(std::ceil((visible.getMaxX() - mBounds.getMinX()) / logicalX)));
        const int endY = std::min(height, int(std::ceil((visible.getMaxY() - mBounds.getMinY()) / logicalY)));
        const int size = mPrinting ? 1024 : OfdSource::TileSize;
        // Supersample the tiles only while the page is small on screen: above
        // ~200 dpi every stroke is wider than a device pixel anyway, so the
        // extra samples would cost time without changing the result.
        const int tileFactor
            = !mPrinting && pixelWidth / mBounds.getWidth() * 25.4 <= 200.0
                  ? OfdSource::supersampleFactor()
                  : 1;
        const auto paint = [&](Bitmap bitmap, double w, double h, double x, double y) {
            if (!bitmap.IsEmpty())
                visitor.visit(new drawinglayer::primitive2d::BitmapPrimitive2D(
                    std::move(bitmap), basegfx::utils::createScaleTranslateB2DHomMatrix(
                        w, h, mBounds.getMinX() + x, mBounds.getMinY() + y)));
        };
        // Thumbnail and off-screen consumers keep a bounded synchronous preview.
        const bool async = !mPrinting && hasViewport && std::max(pixelWidth, pixelHeight) > size;
        if (async)
        {
            // Keep the asynchronous fallback useful on a full HD screen. The
            // 512-pixel thumbnail was enlarged over the whole page and made
            // the initial reading view look blurred until all tiles arrived.
            const double factor = OfdSource::PreviewSize
                                   / std::max(mBounds.getWidth(), mBounds.getHeight());
            const int pw = std::max(1, int(std::lround(mBounds.getWidth() * factor)));
            const int ph = std::max(1, int(std::lround(mBounds.getHeight() * factor)));
            const ofd_rect preview{0, 0, pw, ph};
            paint(mSource->tile(mIndex, pw, ph, preview, true, true, 1),
                  mBounds.getWidth(), mBounds.getHeight(), 0, 0);
        }
        std::vector<ofd_rect> regions;
        for (int y = firstY / size * size; y < endY; y += size)
            for (int x = firstX / size * size; x < endX; x += size)
                regions.push_back({x, y, std::min(size, width - x), std::min(size, height - y)});
        if (async)
            mSource->requestViewport(mIndex, width, height, regions);
        for (const auto& rect : regions)
            paint(mPrinting ? mSource->printTile(mIndex, width, height, rect)
                            : mSource->tile(mIndex, width, height, rect, async, false, tileFactor),
                  rect.width * logicalX, rect.height * logicalY, rect.x * logicalX, rect.y * logicalY);

    }
};

class OfdPageObject final : public SdrRectObj
{
    std::shared_ptr<OfdSource> mSource;
    int mIndex;

    void createPrimitive(drawinglayer::primitive2d::Primitive2DDecompositionVisitor& visitor,
                         bool printing) const
    {
        const auto& bounds = GetSnapRect();
        visitor.visit(new OfdPagePrimitive(mSource, mIndex,
            basegfx::B2DRange(bounds.Left(), bounds.Top(),
                              bounds.Left() + bounds.GetWidth(), bounds.Top() + bounds.GetHeight()),
            printing));
    }

    class ObjectContact final : public sdr::contact::ViewObjectContactOfSdrObj
    {
    public:
        using ViewObjectContactOfSdrObj::ViewObjectContactOfSdrObj;

    private:
        void createPrimitive2DSequence(
            const sdr::contact::DisplayInfo& display,
            drawinglayer::primitive2d::Primitive2DDecompositionVisitor& visitor) const override
        {
            // Exporters paint into a device that never repaints: the tiles an
            // asynchronous request would deliver later never reach the output,
            // so an exported page (PDF, PNG, metafile) has to be rasterized in
            // place. Only a window can be awaited to paint the tiles.
            const auto& contact = GetObjectContact();
            if (contact.isOutputToPrinter() || contact.isOutputToPDFFile()
                || contact.isOutputToRecordingMetaFile())
                static_cast<const OfdPageObject&>(getSdrObject()).createPrimitive(visitor, true);
            else
                ViewObjectContactOfSdrObj::createPrimitive2DSequence(display, visitor);
        }
    };

    class Contact final : public sdr::contact::ViewContactOfSdrObj
    {
    public:
        explicit Contact(OfdPageObject& page) : ViewContactOfSdrObj(page) {}
        sdr::contact::ViewObjectContact& CreateObjectSpecificViewObjectContact(
            sdr::contact::ObjectContact& contact) override
        {
            return *new ObjectContact(contact, *this);
        }

        void createViewIndependentPrimitive2DSequence(
            drawinglayer::primitive2d::Primitive2DDecompositionVisitor& visitor) const override
        {
            const auto& page = static_cast<const OfdPageObject&>(GetSdrObject());
            page.createPrimitive(visitor, false);
        }
    };

    std::unique_ptr<sdr::contact::ViewContact> CreateObjectSpecificViewContact() override
    {
        return std::make_unique<Contact>(*this);
    }

    OfdPageObject(SdrModel& model, const OfdPageObject& page)
        : SdrRectObj(model, page), mSource(page.mSource), mIndex(page.mIndex)
    {
        mSource->attach(mIndex, this);
    }

public:
    OfdPageObject(SdrModel& model, std::shared_ptr<OfdSource> source, int index, const Size& size)
        : SdrRectObj(model, tools::Rectangle(Point(), size)), mSource(std::move(source)), mIndex(index)
    {
        mSource->attach(mIndex, this);
    }

    ~OfdPageObject() override { mSource->detach(this); }

    Graphic printGraphic(sal_Int32 fallbackDpiX, sal_Int32 fallbackDpiY) const
    {
        return mSource->printGraphic(mIndex, fallbackDpiX, fallbackDpiY);
    }

    rtl::Reference<SdrObject> CloneSdrObject(SdrModel& model) const override
    {
        // A duplicated page keeps its own page identity and gets its own preview
        // object that still names the OFD source page, so the deferred editor can
        // convert the copy from the same page as the original.
        return new OfdPageObject(model, *this);
    }

    int OfdIndex() const { return mIndex; }
    const void* Source() const { return mSource.get(); }
};

// The single reader preview object of a page, or nullptr when the page holds
// Draw content. Destination anchors of cross-page links live on the target page
// and must not turn an untouched reader page into a native Draw composite:
// printing and export keep using the vector OFD page for those pages.
const OfdPageObject* findOfdPreview(const SdrPage& page)
{
    const OfdPageObject* preview = nullptr;
    for (sal_uInt32 i = 0; i < page.GetObjCount(); ++i)
    {
        const SdrObject* object = page.GetObj(i);
        if (const auto* candidate = dynamic_cast<const OfdPageObject*>(object))
        {
            if (preview)
                return nullptr;
            preview = candidate;
            continue;
        }
        if (!object->GetName().startsWith("OFD destination "))
            return nullptr;
    }
    return preview;
}
}

bool sd::IsNativeOfdPage(const SdrPage& page) { return findOfdPreview(page) != nullptr; }

bool sd::IsOfdPreviewObject(const SdrObject& object)
{
    return dynamic_cast<const OfdPageObject*>(&object) != nullptr;
}

sd::OfdPagePreview sd::GetOfdPagePreview(SdrPage& page)
{
    OfdPageObject* preview = const_cast<OfdPageObject*>(findOfdPreview(page));
    if (!preview)
        return {};
    return { preview, preview->OfdIndex(), preview->Source() };
}

void sd::RemoveOfdDestinationAnchors(SdrPage& page)
{
    // Destination anchors are written into the target page by the conversion of
    // a linking page. Cloning a page clones them too, and a bookmark is resolved
    // by object name over the whole document (SdDrawDocument::GetObj takes the
    // first match), so a copy that comes before the original would catch the
    // jumps of the original. The copy gets a new page identity, so it must not
    // carry the anchors of the page it was made from.
    std::vector<rtl::Reference<SdrObject>> anchors;
    for (sal_uInt32 index = 0; index < page.GetObjCount(); ++index)
    {
        SdrObject* object = page.GetObj(index);
        if (object->GetName().startsWith("OFD destination "))
            anchors.push_back(object);
    }
    for (auto& anchor : anchors)
    {
        SAL_INFO("sd.ofd", "ofd-anchor-drop page=" << (page.GetPageNum() + 1) / 2 << " name="
                                                  << anchor->GetName());
        page.NbcRemoveObject(anchor->GetOrdNum());
    }
}

Graphic sd::CreateOfdPrintGraphic(const SdrPage& page, sal_Int32 fallbackDpiX,
                                  sal_Int32 fallbackDpiY)
{
    for (sal_uInt32 i = 0; i < page.GetObjCount(); ++i)
        if (const auto* object = dynamic_cast<const OfdPageObject*>(page.GetObj(i)))
            return object->printGraphic(fallbackDpiX, fallbackDpiY);
    return {};
}

bool sd::ImportOfd(SfxMedium& medium, SdDrawDocument& document)
{
    auto source = std::make_shared<OfdSource>();
    if (!source->open(medium.GetPhysicalName()))
        return false;

    const bool wasLocked = document.isLocked();
    const bool undoEnabled = document.IsUndoEnabled();
    document.setLock(true);
    document.EnableUndo(false);
    comphelper::ScopeGuard restore([&] {
        document.EnableUndo(undoEnabled);
        document.setLock(wasLocked);
    });
    document.CreateFirstPages();
    sal_uInt16 duplicate = 0;
    for (size_t index = 1; index < source->PageSizes.size(); ++index)
        duplicate = document.DuplicatePage(duplicate);

    for (size_t index = 0; index < source->PageSizes.size(); ++index)
    {
        SdPage* page = document.GetSdPage(index, PageKind::Standard);
        if (!page)
            return false;
        const auto& size = source->PageSizes[index];
        page->SetSize(size);
        page->SetLeftBorder(0);
        page->SetRightBorder(0);
        page->SetUpperBorder(0);
        page->SetLowerBorder(0);
        rtl::Reference<OfdPageObject> object = new OfdPageObject(document, source, index, size);
        page->InsertObject(object.get());
        object->SetMoveProtect(true);
        object->SetResizeProtect(true);
    }
    // The pages keep the reader preview; the deferred editor converts the
    // current page and every page that is still pending when the document is
    // saved as ODG. A failure here must not break the read-only preview.
    try
    {
        if (!sd::OfdFastDocument::Attach(document, medium))
            SAL_WARN("sd.ofd", "Deferred OFD editing is not available for this document");
    }
    catch (const css::uno::Exception& error)
    {
        SAL_WARN("sd.ofd", "Deferred OFD editing failed: " << error.Message);
    }
    catch (const std::exception& error)
    {
        SAL_WARN("sd.ofd", "Deferred OFD editing failed: " << error.what());
    }
    return true;
}
