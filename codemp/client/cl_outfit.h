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

// cl_outfit.h -- the presets /hood, /cloak and /mask change between (cl_outfit.cpp)

#pragma once

class CGhoul2Info_v;

#define OF_HOOD		1
#define OF_CLOAK	2
#define OF_MASK		4
#define OF_LOOKS	8		// every hood, cloak and mask together
#define OF_MAX		32

int			CL_Outfit_Count( void );
const char	*CL_Outfit_LookName( int look );
qboolean	CL_Outfit_Mine( int i );					// of the character played, or none is
const char	*CL_Outfit_Look( int i, int look );		// its preset's id, "" not set
void		CL_Outfit_SetLook( int i, int look, const char *preset );
int			CL_Outfit_New( const char *preset );		// its number, -1 when there are OF_MAX
void		CL_Outfit_Delete( int i );
const char	*CL_Outfit_Kind( int i, qboolean mask );	// how its cloak, or its mask, comes off
void		CL_Outfit_NextKind( int i, qboolean mask );
int			CL_Outfit_Worn( void );					// the outfit you wear a look of, -1 none

void		CL_Outfit_PoseBody( int client, CGhoul2Info_v &g2, int standFrame );
void		CL_Outfit_Frame( void );
void		CL_Outfit_Hook( char **argv, int argc, const char *message );
void		CL_Outfit_Disconnect( void );
void		CL_Outfit_Init( void );

// cl_animmanager.cpp: a gesture drawn on a player's body, in a custom emote's place
qboolean	CL_AnimManager_GestureStart( int client );
void		CL_AnimManager_GestureStop( int client );
qboolean	CL_AnimManager_GesturePlaying( int client );

// cl_presets.cpp: presets by their ids
int			CL_Presets_Find( const char *id );		// its place, -1 none
const char	*CL_Presets_Model( const char *id );
qboolean	CL_Presets_Wears( const char *id );		// it's what you wear, the name aside
void		CL_Presets_Wear( const char *id, const char *before );
// the Outfits tab; make: a new outfit when what you wear is in none
void		CL_Presets_OpenOutfits( qboolean make );
