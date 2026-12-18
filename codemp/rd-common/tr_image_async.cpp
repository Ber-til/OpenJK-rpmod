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

// OpenJK-rpmod: model textures loading in the background (see tr_image_async.h).
//
// Threading: everything the worker touches is either its own job (nobody else looks at a job between Queue and
// the worker handing it back) or behind s_lock. It never calls ri.*, Z_Malloc or the file system: its memory
// comes from malloc, its file bytes were read by the main thread, and the main thread frees them.

#include "tr_image_async.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <thread>

static std::mutex				s_lock;
static std::condition_variable	s_wake;		// a job queued, or stop
static std::condition_variable	s_idle;		// a job finished
#define ASYNC_MAX_WORKERS		4
#define ASYNC_MEMORY_BUDGET		( 160 * 1024 * 1024 )	// what the jobs being prepared may hold at once (32-bit game)

static std::thread				s_threads[ASYNC_MAX_WORKERS];
static int						s_numThreads;
static bool						s_running;
static bool						s_stop;
static volatile bool			s_cancel;	// the jobs being prepared are thrown away: stop early

static asyncImageJob_t	*s_queueHead, *s_queueTail;	// waiting for the worker
static int				s_active;					// jobs being prepared
static long long		s_activeBytes;				// the memory they're expected to hold
static asyncImageJob_t	*s_doneHead, *s_doneTail;	// prepared, waiting for the main thread
static asyncFreeFileFn	s_freeFile;

int RI_AsyncImage_Milliseconds( void ) {
	using namespace std::chrono;
	static const steady_clock::time_point start = steady_clock::now();
	return (int)duration_cast<milliseconds>( steady_clock::now() - start ).count();
}

static void *Async_Alloc( size_t size ) {
	return malloc( size );
}

/*
================
preparing (worker thread)
================
*/

// one mip step in place, as the renderers' R_MipMap does: a 2x2 box (r_simpleMipMaps 1), or the 4x4
// filter of R_MipMap2. width and height become the halved size (at least 1)
static qboolean Async_Halve( byte *data, int *width, int *height, qboolean simple ) {
	int w = *width, h = *height;

	if ( w == 1 && h == 1 )
		return qtrue;

	if ( !simple && w > 1 && h > 1 ) {
		const int outW = w >> 1, outH = h >> 1;
		const int wMask = w - 1, hMask = h - 1;
		unsigned *in = (unsigned *)data;
		byte *temp = (byte *)malloc( outW * outH * 4 );
		if ( !temp )
			return qfalse;
		for ( int i = 0; i < outH; i++ ) {
			for ( int j = 0; j < outW; j++ ) {
				byte *outpix = temp + ( i * outW + j ) * 4;
				for ( int k = 0; k < 4; k++ ) {
#define PX( y, x ) ( (byte *)&in[ ( (y) & hMask ) * w + ( (x) & wMask ) ] )[k]
					int total =
						1 * PX( i*2-1, j*2-1 ) + 2 * PX( i*2-1, j*2 ) + 2 * PX( i*2-1, j*2+1 ) + 1 * PX( i*2-1, j*2+2 ) +
						2 * PX( i*2,   j*2-1 ) + 4 * PX( i*2,   j*2 ) + 4 * PX( i*2,   j*2+1 ) + 2 * PX( i*2,   j*2+2 ) +
						2 * PX( i*2+1, j*2-1 ) + 4 * PX( i*2+1, j*2 ) + 4 * PX( i*2+1, j*2+1 ) + 2 * PX( i*2+1, j*2+2 ) +
						1 * PX( i*2+2, j*2-1 ) + 2 * PX( i*2+2, j*2 ) + 2 * PX( i*2+2, j*2+1 ) + 1 * PX( i*2+2, j*2+2 );
#undef PX
					outpix[k] = total / 36;
				}
			}
		}
		memcpy( data, temp, outW * outH * 4 );
		free( temp );
	}
	else {
		byte *in = data, *out = data;
		const int row = w * 4;
		int halfW = w >> 1, halfH = h >> 1;

		if ( halfW == 0 || halfH == 0 ) {
			const int n = halfW + halfH;	// the larger
			for ( int i = 0; i < n; i++, out += 4, in += 8 ) {
				out[0] = ( in[0] + in[4] ) >> 1;
				out[1] = ( in[1] + in[5] ) >> 1;
				out[2] = ( in[2] + in[6] ) >> 1;
				out[3] = ( in[3] + in[7] ) >> 1;
			}
		}
		else {
			for ( int i = 0; i < halfH; i++, in += row ) {
				for ( int j = 0; j < halfW; j++, out += 4, in += 8 ) {
					out[0] = ( in[0] + in[4] + in[row+0] + in[row+4] ) >> 2;
					out[1] = ( in[1] + in[5] + in[row+1] + in[row+5] ) >> 2;
					out[2] = ( in[2] + in[6] + in[row+2] + in[row+6] ) >> 2;
					out[3] = ( in[3] + in[7] + in[row+3] + in[row+7] ) >> 2;
				}
			}
		}
	}

	*width = w > 1 ? w >> 1 : 1;
	*height = h > 1 ? h >> 1 : 1;
	return qtrue;
}

// r_colorMipLevels, as R_BlendOverTexture
static void Async_BlendMip( byte *data, int pixels, int level ) {
	static const byte colors[16][4] = {
		{0,0,0,0}, {255,0,0,128}, {0,255,0,128}, {0,0,255,128}, {255,0,0,128}, {0,255,0,128}, {0,0,255,128}, {255,0,0,128},
		{0,255,0,128}, {0,0,255,128}, {255,0,0,128}, {0,255,0,128}, {0,0,255,128}, {255,0,0,128}, {0,255,0,128}, {0,0,255,128},
	};
	const byte *c = colors[level & 15];
	const int inverse = 255 - c[3];
	const int r = c[0] * c[3], g = c[1] * c[3], b = c[2] * c[3];

	for ( int i = 0; i < pixels; i++, data += 4 ) {
		data[0] = ( data[0] * inverse + r ) >> 9;
		data[1] = ( data[1] * inverse + g ) >> 9;
		data[2] = ( data[2] * inverse + b ) >> 9;
	}
}

static void Async_Prepare( asyncImageJob_t *job ) {
	const int start = RI_AsyncImage_Milliseconds();
	byte *pic = NULL;
	int w = 0, h = 0;

	job->ok = qfalse;
	if ( !R_DecodeImage( job->extension, (const byte *)job->fileData, job->fileLen, &pic, &w, &h,
			Async_Alloc, free, job->err, sizeof( job->err ) ) || !pic ) {
		if ( !job->err[0] )
			Q_strncpyz( job->err, "can't be decoded", sizeof( job->err ) );
		return;
	}
	job->sourceWidth = w;
	job->sourceHeight = h;

	// the same refusal as R_FindImageFile's
	if ( ( w & ( w - 1 ) ) || ( h & ( h - 1 ) ) ) {
		snprintf( job->err, sizeof( job->err ), "not a power of two (%dx%d)", w, h );
		free( pic );
		return;
	}

	// r_mapGreyScale (Vulkan, while a map loads), as R_FindImageFile does it
	if ( job->greyScale > 0.0f ) {
		byte *p = pic;
		for ( int i = 0, n = w * h; i < n; i++, p += 4 ) {
			const float luma = 0.2126f * p[0] + 0.7152f * p[1] + 0.0722f * p[2];
			if ( job->greyScale >= 1.0f ) {
				p[0] = p[1] = p[2] = (byte)luma;
			} else {
				for ( int c = 0; c < 3; c++ )
					p[c] = (byte)( p[c] * ( 1.0f - job->greyScale ) + luma * job->greyScale );
			}
		}
	}

	for ( int i = 0; i < job->picmip && ( w > 1 || h > 1 ); i++ ) {
		if ( !Async_Halve( pic, &w, &h, job->simpleMipMaps ) )
			goto outOfMemory;
	}
	if ( job->maxSize > 0 ) {
		while ( w > job->maxSize || h > job->maxSize ) {
			if ( !Async_Halve( pic, &w, &h, job->simpleMipMaps ) )
				goto outOfMemory;
		}
	}
	if ( s_cancel ) {
		free( pic );
		Q_strncpyz( job->err, "cancelled", sizeof( job->err ) );
		return;
	}

	job->width = w;
	job->height = h;

	// alpha in use? (Upload32's scan, which picks the format)
	job->hasAlpha = qfalse;
	for ( int i = 0, n = w * h; i < n; i++ ) {
		if ( pic[i * 4 + 3] != 255 ) {
			job->hasAlpha = qtrue;
			break;
		}
	}

	if ( job->lightScale ) {
		byte *p = pic;
		for ( int i = 0, n = w * h; i < n; i++, p += 4 ) {
			p[0] = job->light[p[0]];
			p[1] = job->light[p[1]];
			p[2] = job->light[p[2]];
		}
	}

	job->compressed = ( job->compress && job->compressedSize
		&& ( job->hasAlpha ? job->compressAlpha : job->compressOpaque ) ) ? qtrue : qfalse;

	// every level's place in one buffer
	{
		int lw = w, lh = h, total = 0, n = 0;
		for ( ;; ) {
			const int size = job->compressed ? job->compressedSize( lw, lh ) : lw * lh * 4;
			job->levelWidth[n] = lw;
			job->levelHeight[n] = lh;
			job->levelOffset[n] = total;
			job->levelSize[n] = size;
			total += size;
			n++;
			if ( !job->mipmap || ( lw == 1 && lh == 1 ) || n == ASYNC_IMAGE_MAX_LEVELS )
				break;
			lw = lw > 1 ? lw >> 1 : 1;
			lh = lh > 1 ? lh >> 1 : 1;
		}
		job->numLevels = n;
		job->dataSize = total;
		job->data = (byte *)malloc( total );
		if ( !job->data )
			goto outOfMemory;
	}

	for ( int level = 0; level < job->numLevels; level++ ) {
		if ( level > 0 ) {
			if ( s_cancel ) {
				free( pic );
				Q_strncpyz( job->err, "cancelled", sizeof( job->err ) );
				return;
			}
			if ( !Async_Halve( pic, &w, &h, job->simpleMipMaps ) )
				goto outOfMemory;
			if ( job->colorMipLevels )
				Async_BlendMip( pic, w * h, level );
		}
		if ( job->compressed )
			job->compress( job->data + job->levelOffset[level], pic, w, h );
		else
			memcpy( job->data + job->levelOffset[level], pic, w * h * 4 );
	}

	free( pic );
	job->ok = qtrue;
	job->prepareMs = RI_AsyncImage_Milliseconds() - start;
	return;

outOfMemory:
	free( pic );
	Q_strncpyz( job->err, "out of memory", sizeof( job->err ) );
}

// what preparing a job is expected to hold at its worst: the decoded image, and its mips or blocks beside it
static long long Async_JobBytes( const asyncImageJob_t *job ) {
	if ( job->expectedWidth > 0 && job->expectedHeight > 0 )
		return (long long)job->expectedWidth * job->expectedHeight * 4 * 2;
	return 16 * 1024 * 1024;
}

// a job may start when nothing is being prepared, or the memory budget has room for it
static bool Async_CanStart( void ) {
	return s_queueHead != NULL && ( s_active == 0 || s_activeBytes + Async_JobBytes( s_queueHead ) <= ASYNC_MEMORY_BUDGET );
}

static void Async_Worker( void ) {
	std::unique_lock<std::mutex> lock( s_lock );

	for ( ;; ) {
		s_wake.wait( lock, [] { return s_stop || Async_CanStart(); } );
		if ( s_stop )
			break;

		asyncImageJob_t *job = s_queueHead;
		s_queueHead = job->next;
		if ( !s_queueHead )
			s_queueTail = NULL;
		job->next = NULL;
		const long long bytes = Async_JobBytes( job );
		s_active++;
		s_activeBytes += bytes;

		lock.unlock();
		Async_Prepare( job );
		lock.lock();

		s_active--;
		s_activeBytes -= bytes;
		if ( s_doneTail )
			s_doneTail->next = job;
		else
			s_doneHead = job;
		s_doneTail = job;
		s_idle.notify_all();
		s_wake.notify_all();	// the memory it held may let another start
	}
}

/*
================
main thread
================
*/

static void Async_FreeJob( asyncImageJob_t *job ) {
	if ( job->fileData && s_freeFile )
		s_freeFile( job->fileData );
	free( job->data );
	free( job );
}

asyncImageJob_t *RI_AsyncImage_NewJob( void ) {
	return (asyncImageJob_t *)calloc( 1, sizeof( asyncImageJob_t ) );
}

void RI_AsyncImage_Queue( asyncImageJob_t *job, asyncFreeFileFn freeFile ) {
	s_freeFile = freeFile;
	job->queuedAt = RI_AsyncImage_Milliseconds();
	job->next = NULL;

	std::lock_guard<std::mutex> lock( s_lock );
	if ( !s_running ) {
		// one worker for each core the game's own thread doesn't need, at most 4 (memory)
		const unsigned cores = std::thread::hardware_concurrency();
		s_numThreads = cores > 1 ? (int)cores - 1 : 1;
		if ( s_numThreads > ASYNC_MAX_WORKERS )
			s_numThreads = ASYNC_MAX_WORKERS;
		s_stop = false;
		s_cancel = false;
		for ( int i = 0; i < s_numThreads; i++ )
			s_threads[i] = std::thread( Async_Worker );
		s_running = true;
	}
	if ( s_queueTail )
		s_queueTail->next = job;
	else
		s_queueHead = job;
	s_queueTail = job;
	s_wake.notify_one();
}

static asyncImageJob_t *Async_TakeOne( void ) {
	std::lock_guard<std::mutex> lock( s_lock );
	asyncImageJob_t *job = s_doneHead;
	if ( job ) {
		s_doneHead = job->next;
		if ( !s_doneHead )
			s_doneTail = NULL;
		job->next = NULL;
	}
	return job;
}

int RI_AsyncImage_Take( int budgetMs, asyncImageDoneFn done ) {
	const int start = RI_AsyncImage_Milliseconds();
	int count = 0;

	for ( ;; ) {
		asyncImageJob_t *job = Async_TakeOne();
		if ( !job )
			break;
		done( job );
		Async_FreeJob( job );
		count++;
		if ( budgetMs >= 0 && RI_AsyncImage_Milliseconds() - start >= budgetMs )
			break;
	}
	return count;
}

int RI_AsyncImage_Throttle( int maxPending, asyncImageDoneFn done ) {
	int count = RI_AsyncImage_Take( -1, done );
	for ( ;; ) {
		{
			std::unique_lock<std::mutex> lock( s_lock );
			int pending = s_active;
			for ( asyncImageJob_t *j = s_queueHead; j; j = j->next )
				pending++;
			if ( pending <= maxPending )
				break;
			s_idle.wait( lock, [] { return s_doneHead != NULL || s_active == 0; } );
		}
		count += RI_AsyncImage_Take( -1, done );
	}
	return count;
}

int RI_AsyncImage_Finish( asyncImageDoneFn done ) {
	{
		std::unique_lock<std::mutex> lock( s_lock );
		s_idle.wait( lock, [] { return s_queueHead == NULL && s_active == 0; } );
	}
	return RI_AsyncImage_Take( -1, done );
}

int RI_AsyncImage_Drop( void ) {
	asyncImageJob_t *queued, *finished;
	int count = 0;
	{
		std::unique_lock<std::mutex> lock( s_lock );
		queued = s_queueHead;
		s_queueHead = s_queueTail = NULL;
		s_cancel = true;
		s_idle.wait( lock, [] { return s_active == 0; } );
		s_cancel = false;
		finished = s_doneHead;
		s_doneHead = s_doneTail = NULL;
	}
	while ( queued ) {
		asyncImageJob_t *next = queued->next;
		Async_FreeJob( queued );
		queued = next;
		count++;
	}
	while ( finished ) {
		asyncImageJob_t *next = finished->next;
		Async_FreeJob( finished );
		finished = next;
		count++;
	}
	return count;
}

void RI_AsyncImage_Stop( void ) {
	RI_AsyncImage_Drop();
	if ( !s_running )
		return;
	{
		std::lock_guard<std::mutex> lock( s_lock );
		s_stop = true;
		s_wake.notify_all();
	}
	for ( int i = 0; i < s_numThreads; i++ )
		s_threads[i].join();
	s_numThreads = 0;
	s_running = false;
	s_stop = false;
}

int RI_AsyncImage_Count( void ) {
	std::lock_guard<std::mutex> lock( s_lock );
	int n = s_active;
	for ( asyncImageJob_t *j = s_queueHead; j; j = j->next )
		n++;
	for ( asyncImageJob_t *j = s_doneHead; j; j = j->next )
		n++;
	return n;
}
