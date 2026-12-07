/* This file is part of the LibreOffice project.
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/. */

#include <ofdsdk.hxx>

#include <osl/module.hxx>
#include <sal/log.hxx>

namespace
{
void moduleAnchor() {}

const osl::Module& ofdModule()
{
    // GdkPixbuf registers types for the lifetime of the process. Keep the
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

template<typename Function> bool resolve(Function& function, const char* name)
{
    function = reinterpret_cast<Function>(ofdModule().getFunctionSymbol(name));
    return function != nullptr;
}

sd::ofd::Api loadApi()
{
    sd::ofd::Api binding;
    if (!ofdModule().is())
        return binding;

    if (!resolve(binding.abi_version, "ofd_abi_version"))
        return binding;
    const auto abi = binding.abi_version();
    if (abi != sd::ofd::ABI_VERSION)
    {
        SAL_WARN("sd.ofd", "libofd.so.0 reports ABI " << abi << ", expected "
                                                       << sd::ofd::ABI_VERSION);
        return binding;
    }

    resolve(binding.status_string, "ofd_status_string");
    const bool required
        = resolve(binding.open_file, "ofd_open_file")
          && resolve(binding.close_document, "ofd_close_document")
          && resolve(binding.page_count, "ofd_page_count")
          && resolve(binding.load_page, "ofd_load_page")
          && resolve(binding.close_page, "ofd_close_page")
          && resolve(binding.page_size, "ofd_page_size")
          && resolve(binding.visit_page_objects, "ofd_visit_page_objects_v10")
          && resolve(binding.visit_navigation, "ofd_visit_navigation")
          && resolve(binding.render_region, "ofd_render_region")
          && resolve(binding.render_region_ex, "ofd_render_region_ex")
          && resolve(binding.cancel_create, "ofd_cancel_create")
          && resolve(binding.cancel_request, "ofd_cancel_request")
          && resolve(binding.cancel_destroy, "ofd_cancel_destroy");
    if (!required)
    {
        SAL_WARN("sd.ofd", "libofd.so.0 is missing a required symbol for ABI "
                               << sd::ofd::ABI_VERSION);
        return binding;
    }

    // PDF page output is an optional consumer. Without it, printing falls back
    // to the raster path.
    if (!resolve(binding.write_pdf_page, "ofd_write_pdf_page"))
        SAL_INFO("sd.ofd", "libofd.so.0 has no ofd_write_pdf_page; using raster print");
    binding.ready = true;
    return binding;
}
}

namespace sd::ofd
{
const Api& api()
{
    static const Api binding = loadApi();
    return binding;
}
}
