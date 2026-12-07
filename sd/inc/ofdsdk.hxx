/* This file is part of the LibreOffice project.
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/. */
#pragma once

#include <ofd.h>

#include <cstdint>

namespace sd::ofd
{
// The ABI implemented by the private libofd.so.0 SDK. The header and the
// runtime library are produced by the same SDK package; the loader refuses a
// library that reports another ABI.
inline constexpr uint32_t ABI_VERSION = 1;

// One process-wide binding to libofd.so.0. The member types are taken from the
// SDK declarations so a header/library mismatch is a compile error here rather
// than a mis-typed indirect call in a caller.
struct Api
{
    decltype(&::ofd_abi_version) abi_version = nullptr;
    decltype(&::ofd_status_string) status_string = nullptr;
    decltype(&::ofd_open_file) open_file = nullptr;
    decltype(&::ofd_close_document) close_document = nullptr;
    decltype(&::ofd_page_count) page_count = nullptr;
    decltype(&::ofd_load_page) load_page = nullptr;
    decltype(&::ofd_close_page) close_page = nullptr;
    decltype(&::ofd_page_size) page_size = nullptr;
    decltype(&::ofd_visit_page_objects_v10) visit_page_objects = nullptr;
    decltype(&::ofd_visit_navigation) visit_navigation = nullptr;
    decltype(&::ofd_render_region) render_region = nullptr;
    decltype(&::ofd_render_region_ex) render_region_ex = nullptr;
    decltype(&::ofd_cancel_create) cancel_create = nullptr;
    decltype(&::ofd_cancel_request) cancel_request = nullptr;
    decltype(&::ofd_cancel_destroy) cancel_destroy = nullptr;
    // Optional: bitmap-only printing remains usable when PDF generation is not
    // present in the library.
    decltype(&::ofd_write_pdf_page) write_pdf_page = nullptr;

    bool ready = false;
};

// Loads libofd.so.0 once, checks the ABI and resolves every required symbol.
const Api& api();

inline const char* statusString(ofd_status status)
{
    const auto& binding = api();
    return binding.status_string ? binding.status_string(status) : "OFD error";
}
}
