/*
===========================================================================
Copyright (C) 1999 - 2005, Id Software, Inc.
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

#include "tr_common.h"

const int MAX_IMAGE_LOADERS = 10;
struct ImageLoaderMap
{
	const char *extension;
	ImageLoaderFn loader;
} imageLoaders[MAX_IMAGE_LOADERS];
int numImageLoaders;

/*
=================
Finds the image loader associated with the given extension.
=================
*/
const ImageLoaderMap *FindImageLoader ( const char *extension )
{
	for ( int i = 0; i < numImageLoaders; i++ )
	{
		if ( Q_stricmp (extension, imageLoaders[i].extension) == 0 )
		{
			return &imageLoaders[i];
		}
	}

	return NULL;
}

/*
=================
Adds a new image loader to load the specified image file extension.
The 'extension' string should not begin with a period (full stop).
=================
*/
qboolean R_ImageLoader_Add ( const char *extension, ImageLoaderFn imageLoader )
{
	if ( numImageLoaders >= MAX_IMAGE_LOADERS )
	{
		ri.Printf (PRINT_DEVELOPER, "R_AddImageLoader: Cannot add any more image loaders (maximum %d).\n", MAX_IMAGE_LOADERS);
		return qfalse;
	}

	if ( FindImageLoader (extension) != NULL )
	{
		ri.Printf (PRINT_DEVELOPER, "R_AddImageLoader: Image loader already exists for extension \"%s\".\n", extension);
		return qfalse;
	}

	ImageLoaderMap *newImageLoader = &imageLoaders[numImageLoaders];
	newImageLoader->extension = extension;
	newImageLoader->loader = imageLoader;

	numImageLoaders++;

	return qtrue;
}

/*
=================
Initializes the image loader, and adds the built-in
image loaders
=================
*/
void R_ImageLoader_Init()
{
	Com_Memset (imageLoaders, 0, sizeof (imageLoaders));
	numImageLoaders = 0;

	R_ImageLoader_Add ("jpg", LoadJPG);
	R_ImageLoader_Add ("png", LoadPNG);
	R_ImageLoader_Add ("tga", LoadTGA);
}

void *R_ImageZoneAlloc( size_t size )
{
	return Z_Malloc( (int)size, TAG_TEMP_WORKSPACE, qfalse );
}

void R_ImageZoneFree( void *p )
{
	Z_Free( p );
}

qboolean R_DecodeImage( const char *extension, const byte *data, int len, byte **pic, int *width, int *height,
	ImageAllocFn allocFn, ImageFreeFn freeFn, char *err, int errSize )
{
	*pic = NULL;
	if ( !Q_stricmp( extension, "jpg" ) || !Q_stricmp( extension, "jpeg" ) )
		return R_DecodeJPG( data, len, pic, width, height, allocFn, freeFn, err, errSize );
	if ( !Q_stricmp( extension, "png" ) )
		return R_DecodePNG( data, len, pic, width, height, allocFn, freeFn, err, errSize );
	if ( !Q_stricmp( extension, "tga" ) )
		return R_DecodeTGA( data, len, pic, width, height, allocFn, freeFn, err, errSize );
	if ( err && errSize > 0 )
		Q_strncpyz( err, "unknown image type", errSize );
	return qfalse;
}

qboolean R_ProbeImageSize( const char *extension, const byte *data, int len, int *width, int *height )
{
	*width = *height = 0;
	if ( !data || len <= 0 )
		return qfalse;

	if ( !Q_stricmp( extension, "png" ) ) {
		// the signature, then the IHDR chunk: width and height, big-endian
		if ( len < 24 || memcmp( data + 12, "IHDR", 4 ) )
			return qfalse;
		*width = ( data[16] << 24 ) | ( data[17] << 16 ) | ( data[18] << 8 ) | data[19];
		*height = ( data[20] << 24 ) | ( data[21] << 16 ) | ( data[22] << 8 ) | data[23];
		return ( *width > 0 && *height > 0 ) ? qtrue : qfalse;
	}

	if ( !Q_stricmp( extension, "tga" ) ) {
		if ( len < 18 )
			return qfalse;
		*width = data[12] | ( data[13] << 8 );
		*height = data[14] | ( data[15] << 8 );
		return ( *width > 0 && *height > 0 ) ? qtrue : qfalse;
	}

	if ( !Q_stricmp( extension, "jpg" ) || !Q_stricmp( extension, "jpeg" ) ) {
		// the markers up to the first start of frame (SOF0-SOF15, not DHT, JPG or DAC)
		if ( len < 4 || data[0] != 0xFF || data[1] != 0xD8 )
			return qfalse;
		int i = 2;
		while ( i + 3 < len ) {
			if ( data[i] != 0xFF ) {
				i++;
				continue;
			}
			const int marker = data[i + 1];
			if ( marker == 0xFF ) {
				i++;
				continue;
			}
			if ( marker == 0x01 || ( marker >= 0xD0 && marker <= 0xD9 ) ) {
				i += 2;
				continue;
			}
			const int segment = ( data[i + 2] << 8 ) | data[i + 3];
			if ( marker >= 0xC0 && marker <= 0xCF && marker != 0xC4 && marker != 0xC8 && marker != 0xCC ) {
				if ( i + 8 >= len )
					return qfalse;
				*height = ( data[i + 5] << 8 ) | data[i + 6];
				*width = ( data[i + 7] << 8 ) | data[i + 8];
				return ( *width > 0 && *height > 0 ) ? qtrue : qfalse;
			}
			if ( segment < 2 )
				return qfalse;
			i += 2 + segment;
		}
		return qfalse;
	}
	return qfalse;
}

qboolean R_ReadImageFile( const char *shortname, void **data, int *len, char *extension, int extensionSize )
{
	static const char *exts[] = { "jpg", "png", "tga" };
	char extensionlessName[MAX_QPATH];
	char name[MAX_QPATH];
	const char *own = COM_GetExtension( shortname );

	*data = NULL;
	*len = 0;
	if ( own[0] && FindImageLoader( own ) ) {
		*len = ri.FS_ReadFile( shortname, data );
		if ( *data && *len > 0 ) {
			Q_strncpyz( extension, own, extensionSize );
			return qtrue;
		}
		if ( *data ) {
			ri.FS_FreeFile( *data );
			*data = NULL;
		}
	}

	COM_StripExtension( shortname, extensionlessName, sizeof( extensionlessName ) );
	for ( size_t i = 0; i < ARRAY_LEN( exts ); i++ ) {
		if ( own[0] && !Q_stricmp( own, exts[i] ) )
			continue;		// already tried
		Com_sprintf( name, sizeof( name ), "%s.%s", extensionlessName, exts[i] );
		*len = ri.FS_ReadFile( name, data );
		if ( *data && *len > 0 ) {
			Q_strncpyz( extension, exts[i], extensionSize );
			return qtrue;
		}
		if ( *data ) {
			ri.FS_FreeFile( *data );
			*data = NULL;
		}
	}
	*len = 0;
	return qfalse;
}

/*
=================
Loads any of the supported image types into a cannonical
32 bit format.
=================
*/
void R_LoadImage( const char *shortname, byte **pic, int *width, int *height ) {
	*pic = NULL;
	*width = 0;
	*height = 0;

	// Try loading the image with the original extension (if possible).
	const char *extension = COM_GetExtension (shortname);
	const ImageLoaderMap *imageLoader = FindImageLoader (extension);
	if ( imageLoader != NULL )
	{
		imageLoader->loader (shortname, pic, width, height);
		if ( *pic )
		{
			return;
		}
	}

	// Loop through all the image loaders trying to load this image.
	char extensionlessName[MAX_QPATH];
	COM_StripExtension(shortname, extensionlessName, sizeof( extensionlessName ));
	for ( int i = 0; i < numImageLoaders; i++ )
	{
		const ImageLoaderMap *tryLoader = &imageLoaders[i];
		if ( tryLoader == imageLoader )
		{
			// Already tried this one.
			continue;
		}

		const char *name = va ("%s.%s", extensionlessName, tryLoader->extension);
		tryLoader->loader (name, pic, width, height);
		if ( *pic )
		{
			return;
		}
	}
}
