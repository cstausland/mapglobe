// The files of data/ that are in the program (base_layer.c).

#pragma once

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

extern const unsigned char mapglobe_basemaps_json[];
extern const size_t mapglobe_basemaps_json_size;
extern const unsigned char mapglobe_heights_json[];
extern const size_t mapglobe_heights_json_size;
/// Natural Earth, zoom 0: the western half and the eastern.
extern const unsigned char mapglobe_natural_earth_west[];
extern const size_t mapglobe_natural_earth_west_size;
extern const unsigned char mapglobe_natural_earth_east[];
extern const size_t mapglobe_natural_earth_east_size;

#ifdef __cplusplus
}
#endif
