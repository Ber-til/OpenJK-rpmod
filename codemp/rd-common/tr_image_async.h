/*
===========================================================================
Copyright (C) 2026, OpenJK-rpmod contributors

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

// OpenJK-rpmod: textures load in the background: model textures (skins) asked for mid-game, and while a map
// loads, all its mipmapped textures, prepared by several workers at once and finished at the end of the
// registration.
//
// The renderer reads the file on the main thread (the file system isn't thread-safe), hands it to one worker
// thread with what it needs to know, and returns a placeholder image straight away. The worker decodes the file,
// halves it down to the size cap, light-scales it, builds its mip chain and compresses it if asked, all with
// malloc and no ri.* call. The renderer then takes the finished jobs between frames, a few milliseconds' worth
// at a time, and uploads them into the same image_t, which every shader and skin already points at.
//
// Shared by rd-vanilla and rd-vulkan: both prepare a texture the same way (halving, light scale, mips, DXT5).

#pragma once

#include "tr_common.h"

#define ASYNC_IMAGE_MAX_LEVELS	16

typedef void (*asyncCompressFn)( byte *dst, byte *src, int width, int height );	// RGBA -> DXT5 blocks
typedef int (*asyncCompressedSizeFn)( int width, int height );

typedef struct asyncImageJob_s {
	// asked for (filled on the main thread)
	void			*image;					// the renderer's image_t
	char			name[MAX_QPATH];
	char			extension[8];
	void			*fileData;				// ri.FS_ReadFile's buffer: only the main thread frees it
	int				fileLen;

	int				picmip;					// halvings first
	int				maxSize;				// then halved until no side is larger (0: no cap)
	qboolean		mipmap;
	qboolean		simpleMipMaps;			// r_simpleMipMaps
	qboolean		colorMipLevels;			// r_colorMipLevels
	qboolean		lightScale;				// light[] applied to RGB
	byte			light[256];
	asyncCompressFn			compress;		// NULL: never compressed
	asyncCompressedSizeFn	compressedSize;
	qboolean		compressOpaque;			// compress when the image has no alpha
	qboolean		compressAlpha;			// compress when it has
	int				rendererFlags;			// the renderer's own, untouched
	int				expectedWidth;			// from the file's header (R_ProbeImageSize), 0 if not known:
	int				expectedHeight;			// what preparing it will hold, against the workers' memory budget
	float			greyScale;				// r_mapGreyScale while a map loads (Vulkan): 0 none, 1 grey

	int				readMs;					// timing for r_imageLoadTimes
	int				queuedAt;

	// done (filled by the worker)
	qboolean		ok;
	char			err[160];
	int				sourceWidth, sourceHeight;
	int				width, height;			// the first level, after picmip and the cap
	qboolean		hasAlpha;
	qboolean		compressed;
	int				numLevels;
	int				levelOffset[ASYNC_IMAGE_MAX_LEVELS];
	int				levelSize[ASYNC_IMAGE_MAX_LEVELS];
	int				levelWidth[ASYNC_IMAGE_MAX_LEVELS];
	int				levelHeight[ASYNC_IMAGE_MAX_LEVELS];
	byte			*data;					// every level, one after the other (malloc)
	int				dataSize;
	int				prepareMs;

	struct asyncImageJob_s	*next;
} asyncImageJob_t;

typedef void (*asyncImageDoneFn)( asyncImageJob_t *job );
typedef void (*asyncFreeFileFn)( void *fileData );

// a new, zeroed job (main thread)
asyncImageJob_t *RI_AsyncImage_NewJob( void );
// starts the worker if needed and queues the job; the module owns it from here (main thread)
void RI_AsyncImage_Queue( asyncImageJob_t *job, asyncFreeFileFn freeFile );
// hands finished jobs to done() until budgetMs have gone by (at least one; budgetMs < 0: every finished job).
// done() frees nothing: the module frees the job, its data and its file afterwards. Returns how many.
int RI_AsyncImage_Take( int budgetMs, asyncImageDoneFn done );
// hands every finished job to done(), then waits until no more than maxPending are queued or being prepared,
// handing the ones that finish meanwhile to done() too: keeps what's held in memory down while a map loads
int RI_AsyncImage_Throttle( int maxPending, asyncImageDoneFn done );
// waits for every queued job and hands them all to done(); returns how many
int RI_AsyncImage_Finish( asyncImageDoneFn done );
// throws every job away without done(), waiting for the one being prepared; returns how many
int RI_AsyncImage_Drop( void );
// Drop, then stops the worker thread (before the renderer is unloaded)
void RI_AsyncImage_Stop( void );
// jobs queued, being prepared or finished but not taken yet
int RI_AsyncImage_Count( void );
// the milliseconds clock the module uses
int RI_AsyncImage_Milliseconds( void );
