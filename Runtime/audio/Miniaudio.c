/* The implementation of miniaudio, which decodes files and talks to the sound card, with stb_vorbis for .ogg files.
   What it leaves out is set in CMakeLists.txt, because all users of the header have to agree. */
#define STB_VORBIS_HEADER_ONLY
#include <extras/stb_vorbis.c>

#define MINIAUDIO_IMPLEMENTATION
#include <miniaudio.h>

#undef STB_VORBIS_HEADER_ONLY
#include <extras/stb_vorbis.c>
