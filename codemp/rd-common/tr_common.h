/*
===========================================================================
Copyright (C) 2000 - 2013, Raven Software, Inc.
Copyright (C) 2001 - 2013, Activision, Inc.
Copyright (C) 2005 - 2015, ioquake3 contributors
Copyright (C) 2013 - 2015, OpenJK contributors

This file is part of the OpenJK source code.

OpenJK is free software; you can redistribute it and/or modify it
under the terms of the GNU General Public License version 2 as
published by the Free Software Foundation.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with this program; if not, see <http://www.gnu.org/licenses/>.
===========================================================================
*/

#ifndef TR_COMMON_H
#define TR_COMMON_H

#include "../rd-common/tr_public.h"
#include "../rd-common/tr_font.h"

extern refimport_t ri;

/*
================================================================================
 Noise Generation
================================================================================
*/
// Initialize the noise generator.
void R_NoiseInit( void );

// Get random 4-component vector.
float R_NoiseGet4f( float x, float y, float z, float t );

// Get the noise time.
float GetNoiseTime( int t );

/*
================================================================================
 Image Loading
================================================================================
*/
// Initialize the image loader.
void R_ImageLoader_Init();

typedef void (*ImageLoaderFn)( const char *filename, byte **pic, int *width, int *height );

// Adds a new image loader to handle a new image type. The extension should not
// begin with a period (a full stop).
qboolean R_ImageLoader_Add( const char *extension, ImageLoaderFn imageLoader );

// Load an image from file.
void R_LoadImage( const char *shortname, byte **pic, int *width, int *height );

// Load raw image data from TGA image.
void LoadTGA( const char *name, byte **pic, int *width, int *height );

// Load raw image data from JPEG image.
void LoadJPG( const char *filename, byte **pic, int *width, int *height );

// Load raw image data from PNG image.
void LoadPNG( const char *filename, byte **data, int *width, int *height );

// RPMod: decoding from bytes already in memory. With malloc/free as the allocator these make no ri.* call
// and touch no shared state, so a worker thread can run them (tr_image_async.cpp). err gets why it failed.
typedef void *(*ImageAllocFn)( size_t size );
typedef void (*ImageFreeFn)( void *p );
qboolean R_DecodeJPG( const byte *data, int len, byte **pic, int *width, int *height, ImageAllocFn allocFn, ImageFreeFn freeFn, char *err, int errSize );
qboolean R_DecodePNG( const byte *data, int len, byte **pic, int *width, int *height, ImageAllocFn allocFn, ImageFreeFn freeFn, char *err, int errSize );
qboolean R_DecodeTGA( const byte *data, int len, byte **pic, int *width, int *height, ImageAllocFn allocFn, ImageFreeFn freeFn, char *err, int errSize );
// by the extension ("jpg", "png", "tga"); qfalse for any other
qboolean R_DecodeImage( const char *extension, const byte *data, int len, byte **pic, int *width, int *height, ImageAllocFn allocFn, ImageFreeFn freeFn, char *err, int errSize );
// the zone allocator the file loaders above use (main thread only)
void *R_ImageZoneAlloc( size_t size );
void R_ImageZoneFree( void *p );
// Reads an image's file as R_LoadImage would find it (its own extension first, then jpg, png, tga), without
// decoding it: *data is ri.FS_ReadFile's buffer (free it with ri.FS_FreeFile), extension the one found.
// Main thread only.
qboolean R_ReadImageFile( const char *shortname, void **data, int *len, char *extension, int extensionSize );
// An image's width and height from its file's header (jpg, png, tga), without decoding it; qfalse if they can't
// be told (the file is then decoded to find out). Thread-safe.
qboolean R_ProbeImageSize( const char *extension, const byte *data, int len, int *width, int *height );


/*
================================================================================
 Image saving
================================================================================
*/
// Convert raw image data to JPEG format and store in buffer.
size_t RE_SaveJPGToBuffer( byte *buffer, size_t bufSize, int quality, int image_width, int image_height, byte *image_buffer, int padding );

// Save raw image data as JPEG image file.
void RE_SaveJPG( const char * filename, int quality, int image_width, int image_height, byte *image_buffer, int padding );

// Save raw image data as PNG image file.
int RE_SavePNG( const char *filename, byte *buf, size_t width, size_t height, int byteDepth );

#endif
