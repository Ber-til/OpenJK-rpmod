// cl_film.h -- mp4 videos made on a thread of their own (cl_film.cpp), for cl_avi.cpp

#pragma once

qboolean	CL_Film_Available( void );		// FFmpeg is there
// osPath the file, shown its name for messages; rate of the 16 bit stereo sound, 0 none
qboolean	CL_Film_Open( const char *osPath, const char *shown, int width, int height, int fps, int rate );
byte		*CL_Film_Buffer( qboolean wait );		// for the renderer to fill; NULL: no room, leave this one out
void		CL_Film_Picture( int index );			// it did
void		CL_Film_Sound( const short *pcm, int pairs );					// NULL: silence
void		CL_Film_Close( void );
qboolean	CL_Film_Failed( void );
void		CL_Film_Frame( void );
void		CL_Film_Shutdown( void );
