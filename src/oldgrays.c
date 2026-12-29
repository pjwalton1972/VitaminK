/* SPDX-License-Identifier: GPL-3.0-or-later */
/* FreeType 2.4.8's drawing of outlines on its own, under a name that doesn't clash with the current FreeType's. */
#define _STANDALONE_
/* two that the current ftimage.h counts on */
#define FT_STATIC_CAST( type, var )       ( (type)(var) )
#define FT_STATIC_BYTE_CAST( type, var )  ( (type)(unsigned char)(var) )
#define FT_ABS( a )  ( (a) < 0 ? -(a) : (a) ) /* usually from the rest of FreeType */
#define ft_grays_raster  freetype_248_raster
#include "../third_party/freetype-2.4.8/ftgrays.c"
