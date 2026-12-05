/* This file is part of the LibreOffice project.
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/. */

#include <sdoffilter.hxx>
#include <OfdFastDocument.hxx>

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
#include <osl/module.hxx>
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
#include <list>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <thread>
#include <vector>

namespace
{
// Subset of ofd.h, ABI v2. The engine is installed alongside sdlo.
struct ofd_document;
struct ofd_page;
struct ofd_cancel_token;
struct OfdMatrix { double xx, yx, xy, yy, x0, y0; };
struct OfdRect { int32_t x, y, width, height; };

void moduleAnchor() {}

const osl::Module& ofdModule()
{
    // GdkPixbuf registers types for the lifetime of the process. Keep its
    // loader resident across OFD documents.
    static osl::Module module;
    static const bool loaded = [] {
#if defined(_WIN32)
        constexpr auto library = "libofd.dll";
#else
        constexpr auto library = SAL_MODULENAME_WITH_VERSION("ofd", "0");
#endif
        if (module.loadRelative(&moduleAnchor, library))
            return true;
        SAL_WARN("sd.ofd", "Unable to load " << library);
        return false;
    }();
    (void)loaded;
    return module;
}

class OfdSource
{
    using PdfWrite = int32_t (*)(void*, const unsigned char*, size_t);
    using Diagnostic = void (*)(void*, uint32_t, const char*, const char*, const char*);
    int32_t (*mWritePdf)(const ofd_page*, int32_t, int32_t, PdfWrite, void*, uint32_t*,
                         const ofd_cancel_token*, Diagnostic, void*) = nullptr;
    ofd_document* mDocument = nullptr;
    void (*mClose)(ofd_document*) = nullptr;
    int32_t (*mCount)(const ofd_document*) = nullptr;
    int32_t (*mLoadPage)(ofd_document*, int32_t, ofd_page**) = nullptr;
    void (*mClosePage)(ofd_page*) = nullptr;
    int32_t (*mSize)(const ofd_page*, double*, double*) = nullptr;
    int32_t (*mRender)(const ofd_page*, const OfdMatrix*, const OfdRect*, void*, size_t,
                       int32_t, uint32_t, uint32_t*) = nullptr;


    int32_t (*mCreateCancel)(ofd_cancel_token**) = nullptr;
    void (*mCancel)(ofd_cancel_token*) = nullptr;
    void (*mDestroyCancel)(ofd_cancel_token*) = nullptr;
    int32_t (*mRenderCancelable)(const ofd_page*, const OfdMatrix*, const OfdRect*, void*,
                                size_t, int32_t, uint32_t, uint32_t*, const ofd_cancel_token*,
                                Diagnostic, void*) = nullptr;

    struct Key
    {
        int Page, Width, Height, X, Y;
        auto operator<=>(const Key&) const = default;
    };
    struct Tile { Key Index; Bitmap Image; };
    std::mutex mCacheMutex;
    std::list<Tile> mCache;

    using Clock = std::chrono::steady_clock;
    struct Request
    {
        Key Index;
        OfdRect Region;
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


    template<typename Function> bool resolve(Function& function, const char* name)
    {
        function = reinterpret_cast<Function>(ofdModule().getFunctionSymbol(name));
        return function != nullptr;
    }

public:
    static constexpr int TileSize = 512;
    std::vector<Size> PageSizes;

    ~OfdSource()
    {
        mDelivery.Stop();
        if (mWorker.joinable())
        {
            {
                std::lock_guard guard(mCacheMutex);
                mStopping = true;
                if (mActiveCancel)
                    mCancel(mActiveCancel);
            }
            mWake.notify_one();
            mWorker.join();
        }
        if (mDocument)
            mClose(mDocument);
    }

    bool open(const OUString& path)
    {
        if (!ofdModule().is())
            return false;
        uint32_t (*version)() = nullptr;
        int32_t (*openFile)(const char*, ofd_document**) = nullptr;
        if (!resolve(version, "ofd_abi_version") || version() != 2
            || !resolve(openFile, "ofd_open_file") || !resolve(mClose, "ofd_close_document")
            || !resolve(mCount, "ofd_page_count") || !resolve(mLoadPage, "ofd_load_page")
            || !resolve(mClosePage, "ofd_close_page") || !resolve(mSize, "ofd_page_size")
            || !resolve(mRender, "ofd_render_region")
            || !resolve(mCreateCancel, "ofd_cancel_create") || !resolve(mCancel, "ofd_cancel_request")
            || !resolve(mDestroyCancel, "ofd_cancel_destroy")
            || !resolve(mRenderCancelable, "ofd_render_region_ex"))
            return false;
        resolve(mWritePdf, "ofd_write_pdf_page");
        if (auto status = openFile(OUStringToOString(path, RTL_TEXTENCODING_UTF8).getStr(), &mDocument))
        {
            SAL_WARN("sd.ofd", "Unable to open OFD, status " << status);
            return false;
        }

        const auto count = mCount(mDocument);
        if (count < 1 || count > 16000)
            return false;
        PageSizes.reserve(count);
        for (int32_t index = 0; index < count; ++index)
        {
            ofd_page* page = nullptr;
            if (mLoadPage(mDocument, index, &page))
                return false;
            double width = 0;
            double height = 0;
            const auto status = mSize(page, &width, &height);
            mClosePage(page);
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

    void requestViewport(int page, int width, int height, const std::vector<OfdRect>& regions)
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
            mCancel(mActiveCancel);
            mActive.reset();
        }
    }

    Graphic printGraphic(int index, sal_Int32 fallbackDpiX, sal_Int32 fallbackDpiY)
    {
        ofd_page* page = nullptr;
        if (!mWritePdf || mLoadPage(mDocument, index, &page))
            return {};
        comphelper::ScopeGuard close([&] { mClosePage(page); });
        SvMemoryStream stream;
        const auto write = [](void* user, const unsigned char* bytes, size_t length) -> int32_t {
            constexpr sal_uInt64 limit = 128 * 1024 * 1024;
            auto& output = *static_cast<SvMemoryStream*>(user);
            if (length > limit || output.Tell() > limit - length)
                return 1;
            return output.WriteBytes(bytes, length) == length ? 0 : 1;
        };
        uint32_t warnings = 0;
        const auto status = mWritePdf(page, fallbackDpiX, fallbackDpiY, write, &stream, &warnings,
                                      nullptr, nullptr, nullptr);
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

    Bitmap printTile(int index, int width, int height, const OfdRect& rect)
    {
        const Key key{index, width, height, rect.x, rect.y};
        return makeBitmap(rect, render(key, rect, nullptr));
    }

    Bitmap tile(int index, int width, int height, const OfdRect& rect, bool async, bool preview)
    {
        const Key key{index, width, height, rect.x, rect.y};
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
            mCreateCancel(&cancel);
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
                mDestroyCancel(cancel);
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

    std::vector<uint32_t> render(const Key& key, const OfdRect& rect,
                                 const ofd_cancel_token* cancel)
    {
        const auto [index, width, height, x, y] = key;
        ofd_page* page = nullptr;
        if (mLoadPage(mDocument, index, &page))
            return {};
        comphelper::ScopeGuard close([&] { mClosePage(page); });
        double mmWidth = 0;
        double mmHeight = 0;
        if (mSize(page, &mmWidth, &mmHeight))
            return {};
        OfdMatrix matrix{width / mmWidth, 0, 0, height / mmHeight, 0, 0};
        std::vector<uint32_t> pixels(size_t(rect.width) * rect.height);
        const int32_t stride = rect.width * sizeof(uint32_t);
        const size_t length = pixels.size() * sizeof(uint32_t);
        const auto status = cancel
            ? mRenderCancelable(page, &matrix, &rect, pixels.data(), length, stride, 0xffffffff,
                                nullptr, cancel, nullptr, nullptr)
            : mRender(page, &matrix, &rect, pixels.data(), length, stride, 0xffffffff, nullptr);
        if (status)
            return {};
        SAL_INFO("sd.ofd", "Page " << index << " raster " << width << 'x' << height << " tile "
                                    << x << ',' << y << ' ' << rect.width << 'x' << rect.height);
        return pixels;
    }

    static Bitmap makeBitmap(const OfdRect& rect, const std::vector<uint32_t>& pixels)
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
            const double factor = size / std::max(mBounds.getWidth(), mBounds.getHeight());
            const int pw = std::max(1, int(std::lround(mBounds.getWidth() * factor)));
            const int ph = std::max(1, int(std::lround(mBounds.getHeight() * factor)));
            const OfdRect preview{0, 0, pw, ph};
            paint(mSource->tile(mIndex, pw, ph, preview, true, true),
                  mBounds.getWidth(), mBounds.getHeight(), 0, 0);
        }
        std::vector<OfdRect> regions;
        for (int y = firstY / size * size; y < endY; y += size)
            for (int x = firstX / size * size; x < endX; x += size)
                regions.push_back({x, y, std::min(size, width - x), std::min(size, height - y)});
        if (async)
            mSource->requestViewport(mIndex, width, height, regions);
        for (const auto& rect : regions)
            paint(mPrinting ? mSource->printTile(mIndex, width, height, rect)
                            : mSource->tile(mIndex, width, height, rect, async, false),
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
            if (GetObjectContact().isOutputToPrinter())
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
        return new OfdPageObject(model, *this);
    }
};
}

bool sd::IsNativeOfdPage(const SdrPage& page)
{
    // Destination anchors of cross-page links live on the target page and must
    // not turn an untouched reader page into a native Draw composite: printing
    // and export keep using the vector OFD page for those pages.
    const SdrObject* preview = nullptr;
    for (sal_uInt32 i = 0; i < page.GetObjCount(); ++i)
    {
        const SdrObject* object = page.GetObj(i);
        if (dynamic_cast<const OfdPageObject*>(object))
        {
            if (preview)
                return false;
            preview = object;
            continue;
        }
        if (!object->GetName().startsWith("OFD destination "))
            return false;
    }
    return preview != nullptr;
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
