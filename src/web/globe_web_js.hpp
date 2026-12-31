// The functions globe_web.js has for C++. Texts are UTF-8, colours CSS.

#pragma once

#include <cstdint>

extern "C" {
/// Fetch an address, as an image (decoded, its longer side max_size pixels when above 0) or
/// as bytes. The answer: mapglobe_web_image, _bytes or _failed, with the same ticket.
void mapglobe_js_fetch(int host, int ticket, const char* url, int as_image, double max_size);
void mapglobe_js_decode(int host, int ticket, const std::uint8_t* bytes, int size, double max_size);
/// Stop a request: nothing answers it.
void mapglobe_js_abort(int host, int ticket);
/// RGBA pixels, which the caller frees; size: two ints, the width and the height.
std::uint8_t* mapglobe_js_label(const char* text, double pixels, const char* family,
                                const char* colour, const char* background, double padding,
                                int* size);
std::uint8_t* mapglobe_js_symbol(int side, const double* points, int count, double radius,
                                 const char* fill, const char* outline, double outline_width);
/// Why the browser gives this canvas no WebGL 2, in its own words ("" when it does not say).
/// The caller frees it.
char* mapglobe_js_refusal(const char* selector);
int mapglobe_js_attach(int view, const char* selector);
void mapglobe_js_detach(int view);
/// Whether one finger scrolls the page (1) or turns the globe (0).
void mapglobe_js_one_finger(int view, int for_page);
void mapglobe_js_cursor(int view, const char* name);
void mapglobe_js_pixels(int view, int width, int height);
}
