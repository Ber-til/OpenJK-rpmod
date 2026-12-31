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

// cl_assets.h -- RPMod's assets checked for updates and downloaded from inside the game; see cl_assets.cpp

#pragma once

#if defined(USE_ASSET_UPDATER)
void	CL_Assets_Startup( void );				// before FS_InitFilesystem
void	CL_Assets_Init( void );
void	CL_Assets_Frame( void );
void	CL_Assets_Shutdown( void );
void	CL_Assets_Typed( const char *line );	// a line entered in the console

// the window (cl_assetpanel.cpp). It has the feedback window's place: opening one closes the other, and which
// has KEYCATCH_FEEDBACK is asked of CL_AssetPanel_Owns
void	CL_AssetPanel_Init( void );
void	CL_AssetPanel_Shutdown( void );
qboolean CL_AssetPanel_Owns( void );
void	CL_AssetPanel_Close( void );
void	CL_Assets_Apply( void );		// loadpk3: updates kept, in place now
void	CL_AssetPanel_Draw( void );
void	CL_AssetPanel_DrawNotice( qboolean lineTaken );	// on the main menu; lineTaken: cl_update.cpp has the bottom line
void	CL_AssetPanel_MapWanted( const char *mapname );	// a server's map about to be loaded: when it isn't here, it's offered
void	CL_AssetPanel_Frame( void );
void	CL_AssetPanel_KeyEvent( int key );
void	CL_AssetPanel_MouseEvent( int dx, int dy );
#else
#define CL_Assets_Startup()
#define CL_Assets_Init()
#define CL_Assets_Frame()
#define CL_Assets_Shutdown()
#define CL_Assets_Apply()
#define CL_Assets_Typed( line )
#define CL_AssetPanel_Owns()	qfalse
#define CL_AssetPanel_Close()
#define CL_AssetPanel_Draw()
#define CL_AssetPanel_DrawNotice( lineTaken )	( (void)( lineTaken ) )
#define CL_AssetPanel_MapWanted( mapname )
#define CL_AssetPanel_KeyEvent( key )
#define CL_AssetPanel_MouseEvent( dx, dy )
#endif
