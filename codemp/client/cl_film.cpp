/*
===========================================================================
Copyright (C) 2026, OpenJK contributors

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

// cl_film.cpp -- videos made as mp4: H.264 with AAC sound, by the FFmpeg that plays the HD cinematics
// (Windows' own H.264 encoder there, libx264 where the system has it). The game hands over pictures and
// sound (cl_avi.cpp), a thread of its own encodes and writes them, so the game isn't held up.
//
// On a server the game keeps its own time: the server's world goes on whatever a video wants, so a
// picture is taken when one's due, and one missed is shown a little longer. In a demo the clock is the
// video's: every picture is waited for, however long it takes.

#include "client.h"
#include "cl_film.h"

#ifdef USE_FFMPEG_VIDEO

#include <chrono>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>
#include <vector>

extern "C" {
#include <libavformat/avformat.h>
#include <libavcodec/avcodec.h>
#include <libavutil/avutil.h>
#include <libavutil/channel_layout.h>
#include <libavutil/dict.h>
#include <libswscale/swscale.h>
}

#include "sys/sys_loadlib.h"

#ifdef _WIN32
#include <objbase.h>
#endif

#define FM_FUNC( name ) decltype( &::name ) name

static struct {
	qboolean	tried, loaded;
	void		*libs[4];

	FM_FUNC( av_frame_alloc );
	FM_FUNC( av_frame_free );
	FM_FUNC( av_frame_get_buffer );
	FM_FUNC( av_frame_make_writable );
	FM_FUNC( av_channel_layout_default );
	FM_FUNC( av_dict_set );
	FM_FUNC( av_dict_free );
	FM_FUNC( av_strerror );

	FM_FUNC( sws_getContext );
	FM_FUNC( sws_scale );
	FM_FUNC( sws_freeContext );
	FM_FUNC( sws_getCoefficients );
	FM_FUNC( sws_setColorspaceDetails );

	FM_FUNC( avcodec_find_encoder );
	FM_FUNC( avcodec_find_encoder_by_name );
	FM_FUNC( avcodec_alloc_context3 );
	FM_FUNC( avcodec_free_context );
	FM_FUNC( avcodec_open2 );
	FM_FUNC( avcodec_send_frame );
	FM_FUNC( avcodec_receive_packet );
	FM_FUNC( avcodec_parameters_from_context );
	FM_FUNC( av_packet_alloc );
	FM_FUNC( av_packet_free );
	FM_FUNC( av_packet_rescale_ts );

	FM_FUNC( avformat_alloc_output_context2 );
	FM_FUNC( avformat_new_stream );
	FM_FUNC( avformat_write_header );
	FM_FUNC( av_interleaved_write_frame );
	FM_FUNC( av_write_trailer );
	FM_FUNC( avformat_free_context );
	FM_FUNC( avio_open );
	FM_FUNC( avio_closep );
} fm;

enum { FM_AVUTIL, FM_SWSCALE, FM_AVCODEC, FM_AVFORMAT };

static const char *FM_LibraryName( int lib ) {
	static const struct { const char *name; int major; } libs[] = {
		{ "avutil", LIBAVUTIL_VERSION_MAJOR },
		{ "swscale", LIBSWSCALE_VERSION_MAJOR },
		{ "avcodec", LIBAVCODEC_VERSION_MAJOR },
		{ "avformat", LIBAVFORMAT_VERSION_MAJOR },
	};
#if defined( _WIN32 )
	return va( "%s-%d.dll", libs[lib].name, libs[lib].major );
#elif defined( __APPLE__ )
	return va( "lib%s.%d.dylib", libs[lib].name, libs[lib].major );
#else
	return va( "lib%s.so.%d", libs[lib].name, libs[lib].major );
#endif
}

static qboolean FM_Load( void ) {
	qboolean ok = qtrue;

	if ( fm.tried )
		return fm.loaded;
	fm.tried = qtrue;
	// avutil, then swresample, which avcodec needs, found by the system beside it
	for ( int i = 0; i < 4; i++ ) {
		fm.libs[i] = Sys_LoadDll( FM_LibraryName( i ), qtrue );
		if ( !fm.libs[i] ) {
			Com_Printf( "No mp4 videos: %s not found\n", FM_LibraryName( i ) );
			return qfalse;
		}
	}
#define FM_LOAD( lib, name ) \
	if ( ( *(void **)&fm.name = Sys_LoadFunction( fm.libs[lib], #name ) ) == NULL ) { \
		Com_Printf( "No mp4 videos: %s has no %s\n", FM_LibraryName( lib ), #name ); \
		ok = qfalse; \
	}
	FM_LOAD( FM_AVUTIL, av_frame_alloc );
	FM_LOAD( FM_AVUTIL, av_frame_free );
	FM_LOAD( FM_AVUTIL, av_frame_get_buffer );
	FM_LOAD( FM_AVUTIL, av_frame_make_writable );
	FM_LOAD( FM_AVUTIL, av_channel_layout_default );
	FM_LOAD( FM_AVUTIL, av_dict_set );
	FM_LOAD( FM_AVUTIL, av_dict_free );
	FM_LOAD( FM_AVUTIL, av_strerror );
	FM_LOAD( FM_SWSCALE, sws_getContext );
	FM_LOAD( FM_SWSCALE, sws_scale );
	FM_LOAD( FM_SWSCALE, sws_freeContext );
	FM_LOAD( FM_SWSCALE, sws_getCoefficients );
	FM_LOAD( FM_SWSCALE, sws_setColorspaceDetails );
	FM_LOAD( FM_AVCODEC, avcodec_find_encoder );
	FM_LOAD( FM_AVCODEC, avcodec_find_encoder_by_name );
	FM_LOAD( FM_AVCODEC, avcodec_alloc_context3 );
	FM_LOAD( FM_AVCODEC, avcodec_free_context );
	FM_LOAD( FM_AVCODEC, avcodec_open2 );
	FM_LOAD( FM_AVCODEC, avcodec_send_frame );
	FM_LOAD( FM_AVCODEC, avcodec_receive_packet );
	FM_LOAD( FM_AVCODEC, avcodec_parameters_from_context );
	FM_LOAD( FM_AVCODEC, av_packet_alloc );
	FM_LOAD( FM_AVCODEC, av_packet_free );
	FM_LOAD( FM_AVCODEC, av_packet_rescale_ts );
	FM_LOAD( FM_AVFORMAT, avformat_alloc_output_context2 );
	FM_LOAD( FM_AVFORMAT, avformat_new_stream );
	FM_LOAD( FM_AVFORMAT, avformat_write_header );
	FM_LOAD( FM_AVFORMAT, av_interleaved_write_frame );
	FM_LOAD( FM_AVFORMAT, av_write_trailer );
	FM_LOAD( FM_AVFORMAT, avformat_free_context );
	FM_LOAD( FM_AVFORMAT, avio_open );
	FM_LOAD( FM_AVFORMAT, avio_closep );
#undef FM_LOAD
	fm.loaded = ok;
	return ok;
}

#define FM_QUEUE_BYTES	( 64 * 1024 * 1024 )	// pictures waiting for the encoder, at most (3 at least)

struct fmItem_t {
	std::vector<byte>	*rgb;		// a picture as the renderer gave it (CL_Film_Buffer); NULL sound
	int					index;		// which of the video's
	std::vector<short>	pcm;
};

enum { FM_IDLE, FM_OPENING, FM_RUNNING, FM_FAILED, FM_DONE };

static struct {
	std::thread					*thread;
	std::mutex					lock;
	std::condition_variable		wake, room;
	std::deque<fmItem_t>		queue;
	std::vector<std::vector<byte> *> spare;		// buffers to use again
	std::vector<byte>			*filling;		// the renderer's, until it gives it back
	int							pictures;		// in the queue
	int							maxPictures;
	qboolean					ending;
	int							state;

	// set before the thread starts
	char						path[MAX_OSPATH], shown[MAX_QPATH];
	int							srcW, srcH, w, h, fps, rate;

	// told when it's done
	char						error[256];
	const char					*encoder;
	int							written, repeated, missed;
	double						busyMs;
} fl;

/*
===============================================================================

The thread: encodes and writes

===============================================================================
*/

#define FM_BANDS	4

typedef struct {
	AVFormatContext	*fmt;
	AVCodecContext	*venc, *aenc;
	AVStream		*vst, *ast;
	AVFrame			*vframe, *aframe;
	AVPacket		*pkt;
	SwsContext		*sws[2][FM_BANDS];		// red or blue first; each a part of the picture, on a thread of its own
	int				bandY[FM_BANDS + 1];
	int64_t			vpts, apts;
	std::vector<short> pcm;
	qboolean		header;
} fmWriter_t;

static void FM_Error( const char *what, int err ) {
	char text[128] = "";

	if ( err < 0 )
		fm.av_strerror( err, text, sizeof( text ) );
	std::lock_guard<std::mutex> hold( fl.lock );
	if ( !fl.error[0] )
		Com_sprintf( fl.error, sizeof( fl.error ), "%s%s%s", what, text[0] ? ": " : "", text );
}

// an encoder tried: opened, or NULL
static AVCodecContext *FM_TryVideo( const char *name, AVPixelFormat pix, qboolean globalHeader ) {
	const AVCodec *codec = fm.avcodec_find_encoder_by_name( name );
	AVCodecContext *c;
	AVDictionary *opts = NULL;

	if ( !codec || !( c = fm.avcodec_alloc_context3( codec ) ) )
		return NULL;
	c->width = fl.w;
	c->height = fl.h;
	c->time_base.num = 1;
	c->time_base.den = fl.fps;
	c->framerate.num = fl.fps;
	c->framerate.den = 1;
	c->pix_fmt = pix;
	c->gop_size = fl.fps;
	c->max_b_frames = 0;
	c->color_range = AVCOL_RANGE_MPEG;
	c->colorspace = AVCOL_SPC_BT709;
	c->color_primaries = AVCOL_PRI_BT709;
	c->color_trc = AVCOL_TRC_BT709;
	// enough to edit it further: 1080p at 60 is about 30 Mbit/s
	c->bit_rate = (int64_t)Com_Clamp( 8e6f, 120e6f, (float)fl.w * fl.h * fl.fps * 0.25f );
	if ( globalHeader )
		c->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
	if ( !strcmp( name, "libx264" ) ) {
		fm.av_dict_set( &opts, "preset", "veryfast", 0 );
		fm.av_dict_set( &opts, "crf", "17", 0 );
		c->bit_rate = 0;
	} else if ( !strcmp( name, "h264_mf" ) ) {
		fm.av_dict_set( &opts, "rate_control", "quality", 0 );
		fm.av_dict_set( &opts, "quality", "90", 0 );
	} else if ( !strcmp( name, "mpeg4" ) ) {
		c->flags |= AV_CODEC_FLAG_QSCALE;
		c->global_quality = 2 * FF_QP2LAMBDA;
	}
	if ( fm.avcodec_open2( c, codec, &opts ) < 0 )
		fm.avcodec_free_context( &c );
	fm.av_dict_free( &opts );
	return c;
}

static qboolean FM_OpenVideo( fmWriter_t *w, qboolean globalHeader ) {
	static const struct { const char *name; AVPixelFormat pix; } tries[] = {
		{ "libx264", AV_PIX_FMT_YUV420P },
		{ "h264_mf", AV_PIX_FMT_NV12 },
		{ "h264_videotoolbox", AV_PIX_FMT_NV12 },
		{ "libopenh264", AV_PIX_FMT_YUV420P },
		{ "mpeg4", AV_PIX_FMT_YUV420P },		// every FFmpeg has it
	};

	for ( size_t i = 0; i < ARRAY_LEN( tries ); i++ ) {
		if ( ( w->venc = FM_TryVideo( tries[i].name, tries[i].pix, globalHeader ) ) != NULL ) {
			fl.encoder = tries[i].name;
			return qtrue;
		}
	}
	FM_Error( "no encoder for the picture", 0 );
	return qfalse;
}

static qboolean FM_OpenAudio( fmWriter_t *w, qboolean globalHeader ) {
	const AVCodec *codec = fm.avcodec_find_encoder( AV_CODEC_ID_AAC );
	AVCodecContext *c;

	if ( !codec || !( c = fm.avcodec_alloc_context3( codec ) ) )
		return qfalse;
	c->sample_rate = fl.rate;
	c->sample_fmt = AV_SAMPLE_FMT_FLTP;
	c->bit_rate = 192000;
	c->time_base.num = 1;
	c->time_base.den = fl.rate;
	fm.av_channel_layout_default( &c->ch_layout, 2 );
	if ( globalHeader )
		c->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
	if ( fm.avcodec_open2( c, codec, NULL ) < 0 || c->frame_size <= 0 ) {
		fm.avcodec_free_context( &c );
		return qfalse;
	}
	w->aenc = c;
	return qtrue;
}

static qboolean FM_Open( fmWriter_t *w ) {
	AVDictionary *opts = NULL;
	qboolean global;
	int err;

	if ( ( err = fm.avformat_alloc_output_context2( &w->fmt, NULL, "mp4", NULL ) ) < 0 || !w->fmt ) {
		FM_Error( "no mp4", err );
		return qfalse;
	}
	global = (qboolean)( ( w->fmt->oformat->flags & AVFMT_GLOBALHEADER ) != 0 );
	if ( !FM_OpenVideo( w, global ) )
		return qfalse;
	if ( !( w->vst = fm.avformat_new_stream( w->fmt, NULL ) ) )
		return qfalse;
	w->vst->time_base = w->venc->time_base;
	w->vst->avg_frame_rate = w->venc->framerate;
	fm.avcodec_parameters_from_context( w->vst->codecpar, w->venc );
	if ( fl.rate && FM_OpenAudio( w, global ) && ( w->ast = fm.avformat_new_stream( w->fmt, NULL ) ) != NULL ) {
		w->ast->time_base = w->aenc->time_base;
		fm.avcodec_parameters_from_context( w->ast->codecpar, w->aenc );
	}
	if ( !( w->pkt = fm.av_packet_alloc() ) || !( w->vframe = fm.av_frame_alloc() ) || !( w->aframe = fm.av_frame_alloc() ) )
		return qfalse;
	w->vframe->format = w->venc->pix_fmt;
	w->vframe->width = fl.w;
	w->vframe->height = fl.h;
	w->vframe->color_range = w->venc->color_range;
	w->vframe->colorspace = w->venc->colorspace;
	if ( ( err = fm.av_frame_get_buffer( w->vframe, 0 ) ) < 0 ) {
		FM_Error( "out of memory", err );
		return qfalse;
	}
	if ( w->aenc ) {
		w->aframe->format = w->aenc->sample_fmt;
		w->aframe->nb_samples = w->aenc->frame_size;
		w->aframe->sample_rate = fl.rate;
		fm.av_channel_layout_default( &w->aframe->ch_layout, 2 );
		if ( ( err = fm.av_frame_get_buffer( w->aframe, 0 ) ) < 0 ) {
			FM_Error( "out of memory", err );
			return qfalse;
		}
	}
	for ( int i = 0; i < FM_BANDS; i++ ) {
		w->bandY[i + 1] = i == FM_BANDS - 1 ? fl.h : ( fl.h * ( i + 1 ) / FM_BANDS ) & ~1;
		const int h = w->bandY[i + 1] - w->bandY[i];

		for ( int bgr = 0; bgr < 2; bgr++ ) {
			w->sws[bgr][i] = fm.sws_getContext( fl.w, h, bgr ? AV_PIX_FMT_BGR0 : AV_PIX_FMT_RGB0, fl.w, h, w->venc->pix_fmt, SWS_BILINEAR, NULL, NULL, NULL );
			if ( !w->sws[bgr][i] ) {
				FM_Error( "couldn't convert the pictures", 0 );
				return qfalse;
			}
			fm.sws_setColorspaceDetails( w->sws[bgr][i], fm.sws_getCoefficients( SWS_CS_ITU709 ), 1, fm.sws_getCoefficients( SWS_CS_ITU709 ), 0, 0, 1 << 16, 1 << 16 );
		}
	}
	if ( ( err = fm.avio_open( &w->fmt->pb, fl.path, AVIO_FLAG_WRITE ) ) < 0 ) {
		FM_Error( "couldn't write the file", err );
		return qfalse;
	}
#if LIBAVFORMAT_VERSION_MAJOR >= 62
	// readable up to where it got to if the game goes down with it
	fm.av_dict_set( &opts, "movflags", "+hybrid_fragmented", 0 );
#endif
	err = fm.avformat_write_header( w->fmt, &opts );
	fm.av_dict_free( &opts );
	if ( err < 0 ) {
		FM_Error( "couldn't start the file", err );
		return qfalse;
	}
	w->header = qtrue;
	return qtrue;
}

// a frame in (NULL: no more), its packets out to the file
static qboolean FM_Encode( fmWriter_t *w, AVCodecContext *enc, AVStream *st, AVFrame *frame ) {
	int err = fm.avcodec_send_frame( enc, frame );

	if ( err < 0 && err != AVERROR_EOF ) {
		FM_Error( "couldn't encode", err );
		return qfalse;
	}
	while ( ( err = fm.avcodec_receive_packet( enc, w->pkt ) ) >= 0 ) {
		fm.av_packet_rescale_ts( w->pkt, enc->time_base, st->time_base );
		w->pkt->stream_index = st->index;
		if ( enc == w->venc && !w->pkt->duration )
			w->pkt->duration = st->time_base.den / ( st->time_base.num * fl.fps );
		if ( ( err = fm.av_interleaved_write_frame( w->fmt, w->pkt ) ) < 0 ) {
			FM_Error( "couldn't write (is the disk full?)", err );
			return qfalse;
		}
	}
	return qtrue;
}

// the picture's band converted: the gamma it wants, then from the bottom up to the encoder's
static void FM_Convert( const fmWriter_t *w, byte *rgb, int band ) {
	const int stride = fl.srcW * 4;
	const byte *after = rgb + stride * fl.srcH, *gamma = after + 1;
	const int y = w->bandY[band], h = w->bandY[band + 1] - y;
	const uint8_t *src[4] = { rgb + stride * ( fl.srcH - 1 - y ), NULL, NULL, NULL };
	const int srcStride[4] = { -stride, 0, 0, 0 };
	qboolean straight = qtrue;
	uint8_t *dst[4] = { NULL, NULL, NULL, NULL };

	for ( int i = 0; i < 3; i++ ) {
		if ( w->vframe->data[i] )
			dst[i] = w->vframe->data[i] + w->vframe->linesize[i] * ( i ? y / 2 : y );
	}
	for ( int i = 0; i < 256; i++ )
		straight = (qboolean)( straight && gamma[i] == i );
	if ( !straight ) {
		byte *p = rgb + stride * ( fl.srcH - y - h );

		for ( const byte *end = p + stride * h; p < end; p += 4 ) {
			p[0] = gamma[p[0]];
			p[1] = gamma[p[1]];
			p[2] = gamma[p[2]];
		}
	}
	fm.sws_scale( w->sws[after[0] ? 1 : 0][band], src, srcStride, 0, h, dst, w->vframe->linesize );
}

// a picture; those missed since the last are that one again
static qboolean FM_Picture( fmWriter_t *w, byte *rgb, int index ) {
	std::thread helpers[FM_BANDS - 1];

	while ( w->vpts > 0 && w->vpts < index ) {
		w->vframe->pts = w->vpts++;
		fl.repeated++;
		if ( !FM_Encode( w, w->venc, w->vst, w->vframe ) )
			return qfalse;
	}
	if ( w->vpts == 0 )
		w->vpts = index;
	if ( fm.av_frame_make_writable( w->vframe ) < 0 )
		return qfalse;
	for ( int i = 1; i < FM_BANDS; i++ )
		helpers[i - 1] = std::thread( FM_Convert, w, rgb, i );
	FM_Convert( w, rgb, 0 );
	for ( int i = 1; i < FM_BANDS; i++ )
		helpers[i - 1].join();
	w->vframe->pts = w->vpts++;
	fl.written++;
	return FM_Encode( w, w->venc, w->vst, w->vframe );
}

static qboolean FM_Sound( fmWriter_t *w, const std::vector<short> *pcm, qboolean last ) {
	const size_t need = w->aenc ? w->aenc->frame_size * 2 : 0;
	size_t at = 0;

	if ( !w->aenc )
		return qtrue;
	if ( pcm )
		w->pcm.insert( w->pcm.end(), pcm->begin(), pcm->end() );
	if ( last && w->pcm.size() % need )
		w->pcm.resize( ( w->pcm.size() / need + 1 ) * need, 0 );
	for ( ; at + need <= w->pcm.size(); at += need ) {
		if ( fm.av_frame_make_writable( w->aframe ) < 0 )
			return qfalse;
		for ( int i = 0; i < w->aenc->frame_size; i++ ) {
			( (float *)w->aframe->data[0] )[i] = w->pcm[at + i * 2] / 32768.0f;
			( (float *)w->aframe->data[1] )[i] = w->pcm[at + i * 2 + 1] / 32768.0f;
		}
		w->aframe->pts = w->apts;
		w->apts += w->aenc->frame_size;
		if ( !FM_Encode( w, w->aenc, w->ast, w->aframe ) )
			return qfalse;
	}
	w->pcm.erase( w->pcm.begin(), w->pcm.begin() + at );
	return qtrue;
}

static void FM_Thread( void ) {
	fmWriter_t w = {};
	qboolean ok;

#ifdef _WIN32
	const HRESULT com = CoInitializeEx( NULL, COINIT_MULTITHREADED );	// Windows' encoder wants it
#endif
	ok = FM_Open( &w );
	{
		std::lock_guard<std::mutex> hold( fl.lock );
		fl.state = ok ? FM_RUNNING : FM_FAILED;
	}
	fl.room.notify_all();

	while ( ok ) {
		fmItem_t item;
		{
			std::unique_lock<std::mutex> hold( fl.lock );

			fl.wake.wait( hold, []{ return !fl.queue.empty() || fl.ending; } );
			if ( fl.queue.empty() )
				break;
			item = std::move( fl.queue.front() );
			fl.queue.pop_front();
		}
		const auto start = std::chrono::steady_clock::now();

		ok = item.rgb ? FM_Picture( &w, item.rgb->data(), item.index ) : FM_Sound( &w, &item.pcm, qfalse );
		fl.busyMs += std::chrono::duration<double, std::milli>( std::chrono::steady_clock::now() - start ).count();
		if ( item.rgb ) {
			std::lock_guard<std::mutex> hold( fl.lock );

			fl.pictures--;
			fl.spare.push_back( item.rgb );
		}
		fl.room.notify_all();
	}
	if ( ok ) {
		ok = (qboolean)( FM_Sound( &w, NULL, qtrue ) && FM_Encode( &w, w.venc, w.vst, NULL )
			&& ( !w.aenc || FM_Encode( &w, w.aenc, w.ast, NULL ) ) );
	}
	if ( w.header ) {
		const int err = fm.av_write_trailer( w.fmt );

		if ( err < 0 )
			FM_Error( "couldn't finish the file", err );
	}
	if ( w.fmt && w.fmt->pb )
		fm.avio_closep( &w.fmt->pb );
	for ( int i = 0; i < FM_BANDS; i++ ) {
		if ( w.sws[0][i] )
			fm.sws_freeContext( w.sws[0][i] );
		if ( w.sws[1][i] )
			fm.sws_freeContext( w.sws[1][i] );
	}
	if ( w.vframe )
		fm.av_frame_free( &w.vframe );
	if ( w.aframe )
		fm.av_frame_free( &w.aframe );
	if ( w.pkt )
		fm.av_packet_free( &w.pkt );
	if ( w.venc )
		fm.avcodec_free_context( &w.venc );
	if ( w.aenc )
		fm.avcodec_free_context( &w.aenc );
	if ( w.fmt )
		fm.avformat_free_context( w.fmt );
#ifdef _WIN32
	if ( SUCCEEDED( com ) )
		CoUninitialize();
#endif
	{
		std::lock_guard<std::mutex> hold( fl.lock );
		if ( fl.state != FM_FAILED )
			fl.state = fl.error[0] ? FM_FAILED : FM_DONE;
	}
	fl.room.notify_all();
}

/*
===============================================================================

The game's side

===============================================================================
*/

// the thread ended: waited for, and what it had left given back
static void FM_Join( void ) {
	if ( !fl.thread )
		return;
	{
		std::lock_guard<std::mutex> hold( fl.lock );
		fl.ending = qtrue;
	}
	fl.wake.notify_all();
	fl.thread->join();
	delete fl.thread;
	fl.thread = NULL;
	for ( size_t i = 0; i < fl.queue.size(); i++ )
		delete fl.queue[i].rgb;
	for ( size_t i = 0; i < fl.spare.size(); i++ )
		delete fl.spare[i];
	delete fl.filling;
	fl.filling = NULL;
	fl.queue.clear();
	fl.spare.clear();
	fl.spare.shrink_to_fit();
}

static void FM_Tell( void ) {
	if ( fl.state == FM_IDLE )
		return;
	if ( fl.state == FM_FAILED ) {
		Com_Printf( S_COLOR_RED "Video %s: %s\n", fl.shown, fl.error[0] ? fl.error : "it went wrong" );
	} else {
		const int all = fl.written + fl.repeated;

		Com_Printf( S_COLOR_GREEN "Video saved: %s" S_COLOR_WHITE " (%.1f s, %i x %i, %i fps, %s)\n", fl.shown, (float)all / fl.fps, fl.w, fl.h, fl.fps, fl.encoder );
		if ( fl.repeated * 20 > all )
			Com_Printf( S_COLOR_YELLOW "%i%% of its pictures are the one before again: the game drew fewer than %i a second, or the encoder couldn't keep up "
				"(%.0f ms each). A lower cl_videoFps, or a smaller window, makes it smoother\n", fl.repeated * 100 / all, fl.fps, fl.busyMs / Q_max( 1, fl.written ) );
	}
	fl.state = FM_IDLE;
}

qboolean CL_Film_Available( void ) {
	return FM_Load();
}

qboolean CL_Film_Open( const char *osPath, const char *shown, int width, int height, int fps, int rate ) {
	if ( !FM_Load() )
		return qfalse;
	// the last one still being written
	FM_Join();
	FM_Tell();
	Q_strncpyz( fl.path, osPath, sizeof( fl.path ) );
	Q_strncpyz( fl.shown, shown, sizeof( fl.shown ) );
	fl.srcW = width;
	fl.srcH = height;
	fl.w = width & ~1;			// H.264 wants even sides
	fl.h = height & ~1;
	fl.fps = fps;
	fl.rate = rate;
	fl.error[0] = '\0';
	fl.encoder = "";
	fl.written = fl.repeated = fl.missed = fl.pictures = 0;
	fl.busyMs = 0.0;
	fl.ending = qfalse;
	fl.maxPictures = Com_Clampi( 3, 12, FM_QUEUE_BYTES / ( width * height * 4 ) );
	fl.state = FM_OPENING;
	fl.thread = new std::thread( FM_Thread );
	{
		std::unique_lock<std::mutex> hold( fl.lock );
		fl.room.wait( hold, []{ return fl.state != FM_OPENING; } );
	}
	if ( fl.state == FM_FAILED ) {
		FM_Join();
		FM_Tell();
		return qfalse;
	}
	return qtrue;
}

// where the renderer puts the next picture (4 bytes a pixel, and 257 after); wait: until there's room
// for one, else NULL and it's left out
byte *CL_Film_Buffer( qboolean wait ) {
	if ( !fl.thread )
		return NULL;
	{
		std::unique_lock<std::mutex> hold( fl.lock );

		if ( wait )
			fl.room.wait( hold, []{ return fl.pictures < fl.maxPictures || fl.state != FM_RUNNING; } );
		if ( fl.state != FM_RUNNING )
			return NULL;
		if ( fl.pictures >= fl.maxPictures ) {
			fl.missed++;
			return NULL;
		}
		if ( !fl.filling && !fl.spare.empty() ) {
			fl.filling = fl.spare.back();
			fl.spare.pop_back();
		}
	}
	if ( !fl.filling )
		fl.filling = new std::vector<byte>( (size_t)fl.srcW * fl.srcH * 4 + 257 );
	return fl.filling->data();
}

// it's filled: which of the video's pictures it is
void CL_Film_Picture( int index ) {
	fmItem_t item;

	if ( !fl.thread || !fl.filling )
		return;
	item.rgb = fl.filling;
	item.index = index;
	fl.filling = NULL;
	{
		std::lock_guard<std::mutex> hold( fl.lock );
		fl.pictures++;
		fl.queue.push_back( std::move( item ) );
	}
	fl.wake.notify_one();
}

// 16 bit stereo; pcm NULL: silence
void CL_Film_Sound( const short *pcm, int pairs ) {
	fmItem_t item;

	if ( !fl.thread || !fl.rate || pairs <= 0 )
		return;
	item.rgb = NULL;
	item.index = 0;
	if ( pcm )
		item.pcm.assign( pcm, pcm + pairs * 2 );
	else
		item.pcm.assign( pairs * 2, 0 );
	{
		std::lock_guard<std::mutex> hold( fl.lock );
		if ( fl.state != FM_RUNNING )
			return;
		fl.queue.push_back( std::move( item ) );
	}
	fl.wake.notify_one();
}

// no more: what's waiting is finished on its thread, told by CL_Film_Frame
void CL_Film_Close( void ) {
	{
		std::lock_guard<std::mutex> hold( fl.lock );
		fl.ending = qtrue;
	}
	fl.wake.notify_all();
}

qboolean CL_Film_Failed( void ) {
	std::lock_guard<std::mutex> hold( fl.lock );

	return (qboolean)( fl.state == FM_FAILED );
}

void CL_Film_Frame( void ) {
	{
		std::lock_guard<std::mutex> hold( fl.lock );
		if ( !fl.thread || !fl.ending || ( fl.state != FM_DONE && fl.state != FM_FAILED ) )
			return;
	}
	FM_Join();
	FM_Tell();
}

void CL_Film_Shutdown( void ) {
	FM_Join();
	FM_Tell();
}

#else // !USE_FFMPEG_VIDEO

qboolean CL_Film_Available( void ) { return qfalse; }
qboolean CL_Film_Open( const char *osPath, const char *shown, int width, int height, int fps, int rate ) { return qfalse; }
byte *CL_Film_Buffer( qboolean wait ) { return NULL; }
void CL_Film_Picture( int index ) { }
void CL_Film_Sound( const short *pcm, int pairs ) { }
void CL_Film_Close( void ) { }
qboolean CL_Film_Failed( void ) { return qfalse; }
void CL_Film_Frame( void ) { }
void CL_Film_Shutdown( void ) { }

#endif // USE_FFMPEG_VIDEO
