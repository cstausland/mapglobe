#include "web/base_layer.h"

const unsigned char mapglobe_basemaps_json[] = {
#embed "basemaps.json"
};
const size_t mapglobe_basemaps_json_size = sizeof mapglobe_basemaps_json;

const unsigned char mapglobe_heights_json[] = {
#embed "heights.json"
};
const size_t mapglobe_heights_json_size = sizeof mapglobe_heights_json;

const unsigned char mapglobe_natural_earth_west[] = {
#embed "natural_earth/0/0/0.jpg"
};
const size_t mapglobe_natural_earth_west_size = sizeof mapglobe_natural_earth_west;

const unsigned char mapglobe_natural_earth_east[] = {
#embed "natural_earth/0/0/1.jpg"
};
const size_t mapglobe_natural_earth_east_size = sizeof mapglobe_natural_earth_east;
