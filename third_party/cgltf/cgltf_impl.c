// The one translation unit with cgltf's implementation (cgltf.h is a single header). Only
// cgltf_parse and the accessor functions are used: the files a model needs come through the
// Host (globe_models), so cgltf's own file reading is never called.
#define CGLTF_IMPLEMENTATION
#include "cgltf.h"
