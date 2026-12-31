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

// cl_assetpanel.h -- what the asset updates' window (cl_assetpanel.cpp) asks of the updater (cl_assets.cpp)

#pragma once

#include "cl_assetcore.h"

const std::vector<assetUpdate_t>	&CL_Assets_List( void );
int				CL_Assets_ListCount( void );		// another each time the list is made anew
// what's going on now: qtrue while there's a check or a download, *getting then which. qfalse: how the last check ended
qboolean		CL_Assets_Now( assetStatus_t &status, qboolean *getting );
qboolean		CL_Assets_CanGet( const assetUpdate_t &u );
qboolean		CL_Assets_IsRPMod( const assetUpdate_t &u );		// RPMod's own: kept for the next start when it's an update
qboolean		CL_Assets_Together( const assetUpdate_t &u );	// goes with RPMod's others
const char		*CL_Assets_Size( int64_t bytes );
void			CL_Assets_Check( void );
void			CL_Assets_Cancel( void );
// these of the list downloaded: only ever from the player's own click or typing
void			CL_Assets_Get( std::vector<int> picked );
