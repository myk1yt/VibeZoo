// Single translation unit for all stb implementations (blueprint §5.4).
// Compiled with /W0 (MSVC) / -w (GCC/Clang) via its own vibezoo_stb OBJECT
// library target in CMake.
#define STBI_NO_STDIO
#define STB_IMAGE_IMPLEMENTATION
#include "stb/stb_image.h"

#define STB_IMAGE_RESIZE_IMPLEMENTATION
#include "stb/stb_image_resize2.h"

#define STB_IMAGE_WRITE_IMPLEMENTATION
#include "stb/stb_image_write.h"
