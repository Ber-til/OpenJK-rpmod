/*
===========================================================================
Copyright (C) 2026 OpenJK-rpmod contributors

This file is part of the OpenJK-rpmod source code.

OpenJK-rpmod is free software; you can redistribute it and/or modify it
under the terms of the GNU General Public License version 2 as published
by the Free Software Foundation.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with this program; if not, see <http://www.gnu.org/licenses/>.
===========================================================================
*/

// cl_spacemoves.cpp -- maneuvers: the shape of each, flown by cl_space.cpp's SP_Fly. Pilot skills (C1B3R's
// skills.py) give them; /space move <name> [left|right] flies one; C1B3R checks it (its MOVES, in the same
// order: a maneuver is its number there) and makes the ship dodge, or NPCs on its tail lose it

#include "client.h"
#include "cl_space_local.h"

typedef struct {
	const char	*name;
	const char	*label;
	int			ms;				// how long it's flown
	int			cooldown;		// ms before it again (C1B3R's, less a little)
	qboolean	sided;			// left or right
} smvDef_t;

static const smvDef_t smvDefs[SMV_COUNT] = {
	{ "juke",      "Juke",      400,  4000,  qtrue },
	{ "roll",      "Roll",      900,  7000,  qtrue },
	{ "break",     "Break",     800,  8000,  qtrue },
	{ "cartwheel", "Cartwheel", 1300, 12000, qtrue },
	{ "koiogran",  "Koiogran",  1200, 14000, qfalse },
	{ "dive",      "Dive",      1500, 18000, qfalse },
};

int SMV_Find( const char *name ) {
	for ( int i = 0; i < SMV_COUNT; i++ )
		if ( !Q_stricmp( name, smvDefs[i].name ) )
			return i;
	return -1;
}

const char *SMV_Name( int i ) {
	return i >= 0 && i < SMV_COUNT ? smvDefs[i].name : "";
}

const char *SMV_Label( int i ) {
	return i >= 0 && i < SMV_COUNT ? smvDefs[i].label : "";
}

int SMV_Ms( int i ) {
	return i >= 0 && i < SMV_COUNT ? smvDefs[i].ms : 0;
}

int SMV_Cooldown( int i ) {
	return i >= 0 && i < SMV_COUNT ? smvDefs[i].cooldown : 0;
}

// eased: slow in and out
static float SMV_Ease( float p ) {
	p = Com_Clamp( 0.0f, 1.0f, p );
	return p * p * ( 3.0f - 2.0f * p );
}

// where the maneuver has the ship at p (0 to 1) of it, added up from its start: degrees rolled (about its nose,
// right positive), pitched (about its left), yawed (about its up, left positive), units moved to its right (as it
// was at the start), and its speed as times its top speed (0: as the throttle has it)
void SMV_Pose( int i, float p, qboolean right, smvPose_t *out ) {
	const float s = right ? 1.0f : -1.0f, e = SMV_Ease( p ), arc = sinf( p * M_PI );

	memset( out, 0, sizeof( *out ) );
	switch ( i ) {
	case SMV_JUKE:
		// a quick sidestep, banking into it and back
		out->side = s * 250.0f * e;
		out->roll = s * 30.0f * arc;
		break;
	case SMV_ROLL:
		// a full roll round the way it flies, drifting aside
		out->roll = s * 360.0f * e;
		out->side = s * 400.0f * e;
		break;
	case SMV_BREAK:
		// a hard turn, banked hard
		out->yaw = -s * 90.0f * e;
		out->roll = s * 70.0f * arc;
		break;
	case SMV_CARTWHEEL:
		// tumbling over and aside, the nose thrown one way and back
		out->roll = s * 360.0f * e;
		out->yaw = -s * 50.0f * sinf( p * M_PI * 2.0f );
		out->pitch = -25.0f * arc;
		out->side = s * 500.0f * e;
		break;
	case SMV_KOIOGRAN:
		// end over end: the nose pulled up and over, then rolled upright, flying back the way it came
		out->pitch = -180.0f * SMV_Ease( p / 0.6f );
		out->roll = 180.0f * SMV_Ease( ( p - 0.6f ) / 0.4f );
		break;
	case SMV_DIVE:
		// twice the boost
		out->speed = 2.0f;
		break;
	}
}
