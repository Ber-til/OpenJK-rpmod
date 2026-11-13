// cl_space.h -- space travel (0.11.0): flights in a galaxy shared by every server's games, through C1B3R

#pragma once

#include "client.h"
#include <stdint.h>

// cl_sha256.cpp
void		CL_Sha256( const void *data, size_t len, uint8_t out[32] );
void		CL_HmacSha256( const uint8_t *key, size_t keyLen, const void *data, size_t len, uint8_t out[32] );

// cl_space.cpp: space drawn where a ship map's sky is; the flight
void		CL_Space_Init( void );
void		CL_Space_SkyScene( const refdef_t *fd );		// before a world view: space as its sky
void		CL_Space_RendererRestarted( void );

// cl_spacenet.cpp: the flight's UDP to C1B3R (packets signed with the flight's key)
qboolean	CL_Space_Packet( const netadr_t *from, msg_t *msg );	// qtrue: it was ours, taken
void		CL_SpaceNet_Init( void );
void		CL_SpaceNet_Frame( void );
void		CL_SpaceNet_Shutdown( void );		// a disconnect or a vid_restart: the flight ends
