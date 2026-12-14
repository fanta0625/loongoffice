#ifndef OFD_ENGINE_H
#define OFD_ENGINE_H

#include <stddef.h>
#include <stdint.h>

#if defined(_WIN32)
#  if defined(OFD_BUILD)
#    define OFD_API __declspec(dllexport)
#  else
#    define OFD_API __declspec(dllimport)
#  endif
#elif defined(__GNUC__)
#  define OFD_API __attribute__((visibility("default")))
#else
#  define OFD_API
#endif

#ifdef __cplusplus
extern "C" {
#endif

typedef struct ofd_document ofd_document;
typedef struct ofd_page ofd_page;
typedef struct ofd_cancel_token ofd_cancel_token;
typedef struct ofd_page_info ofd_page_info;
typedef int32_t ofd_status;

enum {
    OFD_OK = 0,
    OFD_INVALID_ARGUMENT = 1,
    OFD_IO_ERROR = 2,
    OFD_INVALID_DOCUMENT = 3,
    OFD_UNSUPPORTED = 4,
    OFD_LIMIT_EXCEEDED = 5,
    OFD_OUT_OF_MEMORY = 6,
    OFD_RENDER_ERROR = 7,
    OFD_CANCELLED = 8,
    OFD_PASSWORD_REQUIRED = 9,
    OFD_BAD_PASSWORD = 10,
    OFD_BAD_KEY = 11
};

enum {
    OFD_WARNING_UNSUPPORTED_CONTENT = 1u,
    OFD_WARNING_MISSING_RESOURCE = 2u,
    OFD_WARNING_FONT_FALLBACK = 4u,
    OFD_WARNING_DRAW_FLATTENED = 8u /* command needs the earlier page backdrop */
};

typedef struct ofd_matrix {
    double xx, yx, xy, yy, x0, y0;
} ofd_matrix;

typedef struct ofd_rect {
    int32_t x, y, width, height;
} ofd_rect;

typedef struct ofd_box {
    double x, y, width, height;
} ofd_box;

typedef struct ofd_character {
    uint32_t codepoint;
    ofd_box bounds;
} ofd_character;

enum { OFD_LINK_URI = 1, OFD_LINK_GOTO = 2 };

typedef struct ofd_link {
    uint32_t kind;
    int32_t page_index;
    ofd_box bounds;
    const char* uri;
} ofd_link;

typedef void (*ofd_diagnostic_fn)(void* user, uint32_t warnings, const char* entry,
                                  const char* object_id, const char* resource_id);

OFD_API uint32_t ofd_abi_version(void);
OFD_API const char* ofd_status_string(ofd_status status);

/* Open a UTF-8 path, or copy a caller-owned buffer. Out handles are NULL on failure.
 * Keep file contents stable while a file-backed document or any of its pages is open. */
OFD_API ofd_status ofd_open_file(const char* utf8_path, ofd_document** out);
OFD_API ofd_status ofd_open_memory(const void* bytes, size_t length, ofd_document** out);
/* Password-based OFD 2.0 (GM password scheme). The password is UTF-8. */
OFD_API ofd_status ofd_open_file_with_password(const char* utf8_path, const char* password,
                                              ofd_document** out);
OFD_API ofd_status ofd_open_memory_with_password(const void* bytes, size_t length,
                                                const char* password, ofd_document** out);
/* Certificate-based OFD 2.0 (GM certificate scheme). Supply an unencrypted SM2
 * private key in PEM format. The library reads the buffer during the call. */
OFD_API ofd_status ofd_open_file_with_private_key(const char* utf8_path, const void* pem,
                                                 size_t pem_length, ofd_document** out);
OFD_API ofd_status ofd_open_memory_with_private_key(const void* bytes, size_t length,
                                                   const void* pem, size_t pem_length, ofd_document** out);
OFD_API void ofd_close_document(ofd_document* document);
OFD_API int32_t ofd_page_count(const ofd_document* document);

/* DocInfo fields of the DocBody that owns page 0. Fields that are absent (and
 * documents without DocInfo) yield an empty string, never NULL. The pointer is
 * borrowed until ofd_close_document. Unknown fields yield an empty string.
 * Keywords is a list in the standard: its Keyword items are reported as one
 * string joined with "; " after trimming, so a comma inside one keyword stays
 * with that keyword. A legacy Keywords text without Keyword children is
 * reported as written, only trimmed. */
enum {
    OFD_METADATA_TITLE = 1,
    OFD_METADATA_AUTHOR = 2,
    OFD_METADATA_SUBJECT = 3,
    OFD_METADATA_ABSTRACT = 4,
    OFD_METADATA_KEYWORDS = 5,
    OFD_METADATA_CREATOR = 6,
    OFD_METADATA_CREATOR_VERSION = 7,
    OFD_METADATA_CREATION_DATE = 8,
    OFD_METADATA_MODIFICATION_DATE = 9,
    OFD_METADATA_DOC_USAGE = 10
};
OFD_API const char* ofd_document_metadata(const ofd_document* document, uint32_t field);

/* Flat pre-order outline list of the DocBody that owns page 0. Title and parent
 * describe the tree; parent is -1 for top-level entries and the entry index is
 * stable until the document is closed. page_index is -1 when the entry has no
 * usable internal target (no action, an unknown PageID or an external link).
 * A document without outlines reports a count of 0. */
typedef struct ofd_outline_entry {
    const char* title;
    uint32_t depth;
    int32_t parent;
    int32_t page_index;
} ofd_outline_entry;
OFD_API int32_t ofd_outline_count(const ofd_document* document);
OFD_API ofd_status ofd_outline_item(const ofd_document* document, int32_t index,
                                    ofd_outline_entry* out);

/* Page indices are zero-based. A loaded page keeps its document alive. */
OFD_API ofd_status ofd_load_page(ofd_document* document, int32_t index, ofd_page** out);
OFD_API void ofd_close_page(ofd_page* page);
OFD_API ofd_status ofd_page_size(const ofd_page* page, double* width_mm, double* height_mm);


/* Object kinds visited by ofd_visit_page_objects_v10(). */
enum {
    OFD_DRAW_PATH = 1, OFD_DRAW_SVG = 2, OFD_DRAW_PNG = 3, OFD_DRAW_TEXT = 4,
    OFD_DRAW_BEGIN_GROUP = 5, OFD_DRAW_END_GROUP = 6,
    OFD_DRAW_LINK = 7, OFD_DRAW_ANNOTATION = 8, OFD_DRAW_FONT = 9,
    OFD_DRAW_BEGIN_OBJECT = 10, OFD_DRAW_END_OBJECT = 11, OFD_DRAW_PICTURE_FILL = 12,
    OFD_DRAW_PICTURE_CLIP = 13
};
/* Path command kinds (cairo path data order). */
enum {
    OFD_DRAW_MOVE = 0, OFD_DRAW_LINE = 1, OFD_DRAW_CURVE = 2, OFD_DRAW_CLOSE = 3
};
/* Object flags. */
enum {
    OFD_DRAW_FILL = 1, OFD_DRAW_STROKE = 2, OFD_DRAW_EVEN_ODD = 4,
    OFD_DRAW_BOLD = 8, OFD_DRAW_ITALIC = 16, OFD_DRAW_CUSTOM_MITER = 32
};

typedef struct ofd_draw_command {
    int32_t kind;
    double points[6];
} ofd_draw_command;

typedef struct ofd_draw_stop { double offset; uint32_t argb; } ofd_draw_stop;

/* One <Clip> element: the areas of one element are a union and are emitted as
 * one command list with that element's fill rule. Separate entries intersect.
 * Paths are already in page millimetres. */
typedef struct ofd_draw_clip {
    const ofd_draw_command* commands;
    size_t count;
    int32_t even_odd;
} ofd_draw_clip;

enum {
    OFD_DEST_XYZ = 1, OFD_DEST_RECTANGLE, OFD_DEST_PAGE, OFD_DEST_WIDTH, OFD_DEST_HEIGHT
};
typedef struct ofd_draw_object {
    uint32_t kind, flags;
    ofd_box bounds;
    uint32_t fill_argb, stroke_argb;
    double stroke_mm;
    int32_t line_cap, line_join;
    const ofd_draw_command* commands;
    size_t command_count;
    const void* bytes;
    size_t length;
    const char* font_utf8;
    double font_mm;
    double baseline_mm;
    double rotation_degrees;
    const double* text_advances_mm;
    size_t text_advance_count;
    double dash_mm, gap_mm;
    const ofd_draw_stop* fill_stops;
    size_t fill_stop_count;
    int32_t fill_angle_tenths;
    int32_t target_page;
    const char* author;
    const char* modified;
    int32_t rectangular_clip;
    ofd_box clip;
    const ofd_draw_clip* clips;
    size_t clip_count;
    double char_scale;
    int32_t transformed_image;
    ofd_matrix image_matrix;
    const double* dash_pattern_mm;
    size_t dash_count;
    double dash_phase_mm;
    int32_t radial_gradient;
    int32_t gradient_center_x, gradient_center_y;
    const char* annotation_type;
    const char* annotation_subtype;
    double miter_limit;
    ofd_box image_crop;
    const char* source_text;
    int32_t destination_type, destination_flags;
    ofd_box destination;
    double destination_zoom;
    int32_t action_type;
    const void* action_bytes;
    size_t action_length;
    const char* action_extension;
    const char* action_operator;
    int32_t action_volume, action_repeat;
    const char* blend_mode;
    const struct ofd_draw_object* blend_source;
    const void* blend_bytes;
    size_t blend_length;
    ofd_box* projected_bounds;
    /* Page direction the text run advances in, in degrees. It equals
     * rotation_degrees for horizontal text. ReadDirection 90/270 advances the
     * run across the glyph's own x axis, so rotation_degrees (the glyph angle)
     * and this value differ by 90 degrees; a consumer that lays text out along
     * its own x axis rotates the shape by this angle, and ReadDirection 180/270
     * advance against the axis, so this value follows that sense too. A run of
     * one glyph has no run axis of its own: its shape takes rotation_degrees. */
    double text_direction_degrees;
    /* Extra rotation of every glyph about its own origin, in degrees (the OFD
     * CharDirection attribute). The renderer turns each glyph by this angle on
     * top of the object matrix, so a consumer that lays text out itself adds it
     * to rotation_degrees; the run direction is unaffected because the glyph
     * turns in place. */
    int32_t char_direction_degrees;
} ofd_draw_object;

/* Emits the objects of a page in paint order, in page millimetres. Every
 * payload is borrowed until the callback returns; a nonzero result aborts the
 * visit with OFD_CANCELLED. Group markers bracket their contents, which are
 * also in page coordinates.
 *
 * Supported kinds: paths, text, PNG images, groups, links and annotations.
 * OFD_DRAW_ANNOTATION is followed by the annotation's appearance objects.
 * OFD_DRAW_LINK entries carry page-space bounds, destination_type
 * (OFD_LINK_URI or OFD_LINK_GOTO), target_page for internal targets and the
 * URI bytes for external ones. Clips are intersected; text clip areas and
 * Gouraud meshes have no ofd_draw_object form (a path that uses a Gouraud fill
 * reports its fallback solid colour). SVG images and OFD_DRAW_FONT are not
 * emitted. */
typedef int32_t (*ofd_draw_object_fn)(void* user, const ofd_draw_object* object);
/* Visits the document navigation entries in outline order, one OFD_DRAW_LINK
 * per outline entry: title bytes, flags = depth and target_page. */
OFD_API ofd_status ofd_visit_navigation(const ofd_document* document, ofd_draw_object_fn visit,
                                        void* user);
OFD_API ofd_status ofd_visit_page_objects_v10(const ofd_page* page, ofd_draw_object_fn visit,
                                              void* user, uint32_t* warnings);

/* Transform top-left-origin page millimetres to device pixels. The rectangle is
 * in that device coordinate system. Its top left maps to the buffer origin.
 * Pixels are native-endian premultiplied ARGB32 (BGRA bytes on little endian).
 * Stride is bytes per row. The buffer must be 4-byte aligned and cover stride*height.
 * Background 0xAARRGGBB is straight alpha. Output warnings may be NULL.
 * Concurrent calls on live handles are supported. Synchronize closing a handle
 * with its users and give concurrent renders separate output buffers. */
OFD_API ofd_status ofd_render_region(const ofd_page* page, const ofd_matrix* page_to_device,
                                    const ofd_rect* region, void* pixels, size_t length,
                                    int32_t stride, uint32_t background, uint32_t* warnings);

/* One-shot token. Another thread may request cancellation before or during a
 * render. Keep the token alive until all users finish. Discard pixels on failure. */
OFD_API ofd_status ofd_cancel_create(ofd_cancel_token** out);
typedef int32_t (*ofd_cancel_probe_fn)(void* user);
/* The optional probe is called synchronously during rendering. */
OFD_API ofd_status ofd_cancel_create_with_probe(ofd_cancel_probe_fn probe, void* user,
                                                ofd_cancel_token** out);
OFD_API void ofd_cancel_request(ofd_cancel_token* token);
OFD_API void ofd_cancel_destroy(ofd_cancel_token* token);

/* Diagnostics are synchronous. Strings are valid during the callback.
 * Do not re-enter the engine from a diagnostic callback. */
OFD_API ofd_status ofd_render_region_ex(const ofd_page* page, const ofd_matrix* page_to_device,
                                       const ofd_rect* region, void* pixels, size_t length,
                                       int32_t stride, uint32_t background, uint32_t* warnings,
                                       const ofd_cancel_token* cancel,
                                       ofd_diagnostic_fn diagnostic, void* diagnostic_user);

/* Bitmap rasterizer selection for ofd_render_region_ex2().
 * OFD_RENDER_BACKEND_DEFAULT renders with AGG when the build includes it and the
 * object is eligible, and with Cairo otherwise. OFD_RENDER_BACKEND_AGG requests the
 * AGG scanline path and falls back to Cairo per object and in builds without AGG.
 * OFD_RENDER_BACKEND_CAIRO never calls the AGG path. PDF output always uses Cairo
 * and ignores the setting. The backend only affects bitmap pixels; page text,
 * links, warnings and diagnostics do not depend on it. */
typedef enum ofd_render_backend {
    OFD_RENDER_BACKEND_DEFAULT = 0,
    OFD_RENDER_BACKEND_AGG = 1,
    OFD_RENDER_BACKEND_CAIRO = 2
} ofd_render_backend;

/* Nonzero when the backend can rasterize bitmaps in this build. CAIRO and DEFAULT
 * always report nonzero; AGG only when the library was built with AGG support.
 * Unknown values report zero. */
OFD_API int32_t ofd_render_backend_available(ofd_render_backend backend);

/* As ofd_render_region_ex(), with an explicit bitmap backend. The backend is
 * resolved once per call and only read while rendering, so concurrent renders may
 * use different backends. AGG is used only for objects whose transform, blend
 * mode, clip and size it supports; every other object falls back to Cairo, so a
 * requested AGG backend still renders the complete page. Prepared drawing data is
 * tagged with the resolved backend and is not reused by the other backend.
 * Unknown backend values return OFD_INVALID_ARGUMENT. */
OFD_API ofd_status ofd_render_region_ex2(
    const ofd_page* page,
    const ofd_matrix* page_to_device,
    const ofd_rect* region,
    void* pixels,
    size_t length,
    int32_t stride,
    uint32_t background,
    uint32_t* warnings,
    const ofd_cancel_token* cancel,
    ofd_diagnostic_fn diagnostic,
    void* diagnostic_user,
    ofd_render_backend backend);

/* Accept the entire chunk and return zero, or return nonzero to stop writing.
 * The bytes are valid only during this synchronous callback. Callbacks must
 * return normally and must not re-enter the engine. */
typedef int32_t (*ofd_pdf_write_fn)(void* user, const unsigned char* bytes, size_t length);

/* Write a complete single-page PDF on white paper. Positive output DPI affects
 * minimum stroke widths, image substitution and fallback rasterization.
 * The PDF page size follows the OFD page size in mm. Warnings, cancel and
 * diagnostic are optional and follow the rules for ofd_render_region_ex. The
 * output always uses Cairo and is independent of ofd_render_backend.
 * Keep the page and token alive throughout the call. Use independent streams
 * for concurrent calls.
 * Null page or write, or nonpositive DPI: OFD_INVALID_ARGUMENT.
 * Cancellation: OFD_CANCELLED. Write callback failure: OFD_IO_ERROR.
 * PDF generation or finalization failure: OFD_RENDER_ERROR (or
 * OFD_OUT_OF_MEMORY for allocation failure). Other engine errors may propagate.
 * Warnings are zero on failure. Discard all bytes from a failed call. */
OFD_API ofd_status ofd_write_pdf_page(const ofd_page* page, int32_t dpi_x, int32_t dpi_y,
                                     ofd_pdf_write_fn write, void* write_user, uint32_t* warnings,
                                     const ofd_cancel_token* cancel,
                                     ofd_diagnostic_fn diagnostic, void* diagnostic_user);

enum {
    OFD_INTEGRITY_UNSIGNED = 0,
    OFD_INTEGRITY_MATCH = 1,
    OFD_INTEGRITY_MISMATCH = 2,
    OFD_INTEGRITY_UNKNOWN = 3
};

typedef struct ofd_integrity_report {
    uint32_t signatures;
    uint32_t matched_references;
    uint32_t mismatched_references;
    uint32_t unchecked_references;
    uint32_t verified_signature_values;
    uint32_t invalid_signature_values;
} ofd_integrity_report;

/* Check ZIP entries referenced by signatures and supported SES signature values.
 * Verification of embedded certificates, trust, seal authorization and timestamps
 * belongs to the calling application. The result never establishes signer trust. */
OFD_API ofd_status ofd_check_integrity(const ofd_document* document, ofd_integrity_report* report,
                                       uint32_t* result);

/* Snapshot of visible text and basic URI/Goto actions. Bounds are axis-aligned
 * in top-left page millimetres. Ligatures can share the same bounds. Accessors
 * are thread-safe. Text and URIs are borrowed until the snapshot is closed.
 * Text follows object order. Hit test returns -1 when no link contains the point. */
OFD_API ofd_status ofd_page_info_load(const ofd_page* page, ofd_page_info** out);
OFD_API void ofd_page_info_close(ofd_page_info* info);
OFD_API const char* ofd_page_info_text(const ofd_page_info* info);
OFD_API int32_t ofd_page_info_character_count(const ofd_page_info* info);
OFD_API ofd_status ofd_page_info_character(const ofd_page_info* info, int32_t index, ofd_character* out);
/* Search is exact, case-sensitive UTF-8. Return the first character index
 * or -1. count receives the matching range length in Unicode scalar values. */
OFD_API int32_t ofd_page_info_find(const ofd_page_info* info, const char* utf8,
                                  int32_t start, int32_t* count);
OFD_API int32_t ofd_page_info_hit_character(const ofd_page_info* info, double x_mm, double y_mm);

/* Rectangular selection in the same top-left page millimetres as the character
 * bounds. A character is selected when its axis-aligned bounds overlap the
 * rectangle with positive area, so partially covered characters are included.
 * Selected characters are reported in ascending character index (object order),
 * which is the order of the extracted string. Ligatures share one bounds entry
 * and are selected together. A rectangle with zero or negative width or height
 * selects nothing. bounds is the union of the selected character bounds, or all
 * zeros for an empty selection. Existing character indices, text and find()
 * behaviour is unchanged. */
typedef struct ofd_text_selection {
    uint32_t characters;
    int32_t first;
    int32_t last;
    uint32_t length;
    ofd_box bounds;
} ofd_text_selection;
OFD_API ofd_status ofd_page_info_text_range(const ofd_page_info* info, const ofd_box* rect,
                                            ofd_text_selection* selection);
/* Writes the selected UTF-8 text without a terminator. length always receives the
 * byte length; if it exceeds capacity the buffer is left untouched and the call
 * returns OFD_LIMIT_EXCEEDED. Pass NULL with capacity 0 to query the length: a
 * non-empty selection then also returns OFD_LIMIT_EXCEEDED with length set, an
 * empty selection returns OFD_OK with length 0. */
OFD_API ofd_status ofd_page_info_text_range_utf8(const ofd_page_info* info, const ofd_box* rect,
                                                 char* buffer, size_t capacity, size_t* length);
/* Character indices of the selection, in ascending order, or -1 when no
 * character is selected. count receives the total number of matches; when
 * capacity is too small the buffer is left untouched and OFD_LIMIT_EXCEEDED is
 * returned. */
OFD_API ofd_status ofd_page_info_range_characters(const ofd_page_info* info, const ofd_box* rect,
                                                  int32_t* indices, uint32_t capacity,
                                                  uint32_t* count);
OFD_API int32_t ofd_page_info_link_count(const ofd_page_info* info);
OFD_API ofd_status ofd_page_info_link(const ofd_page_info* info, int32_t index, ofd_link* out);
OFD_API int32_t ofd_page_info_hit_link(const ofd_page_info* info, double x_mm, double y_mm);

#ifdef __cplusplus
}
#endif
#endif
