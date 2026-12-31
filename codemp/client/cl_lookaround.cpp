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

// cl_lookaround.cpp -- +lookaround: held, the mouse turns the camera round your character, who goes on
// facing (walking, aiming) as before; let go, the camera comes back behind. Only on your screen.
//
// In third person the turn is added to cg_thirdPersonAngle and cg_thirdPersonPitchOffset as the game
// reads them, the cvars themselves (and so the config) left alone: it places its camera as ever, at
// your distance and not through walls. In first person there's nothing to go round: the view turns.

#include "client.h"

#define LA_BACK_RATE	9.0f		// let go: back behind this fast (per second, eased)
#define LA_MAX_PITCH	80.0f		// the game's own limit for the camera, up and down
#define LA_EYE_DIST		12.0f		// a view this near your eyes is in first person

static struct {
	qboolean	held;
	float		yaw, pitch;			// the camera's, from where it would be
	int			lastTime;
} la;

// the game's handles for the two settings, and whether what it has of them isn't theirs
static struct {
	const char	*name;
	int			handle;
	qboolean	turned;
} laCvars[2] = {
	{ "cg_thirdPersonAngle", -1, qfalse },
	{ "cg_thirdPersonPitchOffset", -1, qfalse },
};

static void LA_Down_f( void ) {
	la.held = qtrue;
}

static void LA_Up_f( void ) {
	la.held = qfalse;
}

qboolean CL_LookAround_Held( void ) {
	return (qboolean)( la.held && cls.state == CA_ACTIVE );
}

// the mouse's turn while it's held: the camera's, not the body's
void CL_LookAround_Turn( float yaw, float pitch ) {
	const float body = AngleNormalize180( cl.snap.ps.viewangles[PITCH] );

	la.yaw = AngleNormalize180( la.yaw + yaw );
	// what's past the limit isn't kept, or the mouse would have to undo it first
	la.pitch = Com_Clamp( Q_min( 0.0f, -LA_MAX_PITCH - body ), Q_max( 0.0f, LA_MAX_PITCH - body ), la.pitch + pitch );
}

void CL_LookAround_Frame( void ) {
	const float dt = la.lastTime ? Com_Clamp( 0.0f, 0.1f, ( cls.realtime - la.lastTime ) / 1000.0f ) : 0.0f;

	la.lastTime = cls.realtime;
	if ( CL_LookAround_Held() )
		return;
	la.yaw *= expf( -LA_BACK_RATE * dt );
	la.pitch *= expf( -LA_BACK_RATE * dt );
	if ( fabsf( la.yaw ) < 0.05f && fabsf( la.pitch ) < 0.05f )
		la.yaw = la.pitch = 0.0f;
}

// the game's own cvars, made and read again every frame: the turn added to the camera's
void CL_LookAround_CvarRegister( vmCvar_t *vmCvar, const char *varName, const char *defaultValue, uint32_t flags ) {
	Cvar_Register( vmCvar, varName, defaultValue, flags );
	for ( int i = 0; vmCvar && i < 2; i++ ) {
		if ( !Q_stricmp( varName, laCvars[i].name ) ) {
			laCvars[i].handle = vmCvar->handle;
			laCvars[i].turned = qfalse;
		}
	}
}

void CL_LookAround_CvarUpdate( vmCvar_t *vmCvar ) {
	Cvar_Update( vmCvar );
	for ( int i = 0; i < 2; i++ ) {
		const float turn = i ? la.pitch : la.yaw;

		if ( vmCvar->handle != laCvars[i].handle || ( !turn && !laCvars[i].turned ) )
			continue;
		vmCvar->value = Cvar_VariableValue( laCvars[i].name ) + turn;
		vmCvar->integer = (int)vmCvar->value;
		laCvars[i].turned = (qboolean)( turn != 0.0f );
	}
}

// in first person: the view itself turned
qboolean CL_LookAround_View( const refdef_t *fd, refdef_t *out ) {
	vec3_t eyes;

	if ( ( !la.yaw && !la.pitch ) || ( fd->rdflags & RDF_NOWORLDMODEL ) || cls.state != CA_ACTIVE
		|| Cvar_VariableIntegerValue( "cg_thirdPerson" ) )
		return qfalse;
	// some of it is in third person whatever the setting: a saber, a vehicle
	VectorCopy( cl.snap.ps.origin, eyes );
	eyes[2] += cl.snap.ps.viewheight;
	if ( fabsf( fd->vieworg[2] - eyes[2] ) > 2.0f * LA_EYE_DIST || cl.snap.ps.m_iVehicleNum || cl.snap.ps.weapon == WP_SABER )
		return qfalse;
	*out = *fd;
	out->viewangles[YAW] += la.yaw;
	out->viewangles[PITCH] = Com_Clamp( -89.0f, 89.0f, AngleNormalize180( fd->viewangles[PITCH] ) + la.pitch );
	AnglesToAxis( out->viewangles, out->viewaxis );
	return qtrue;
}

void CL_LookAround_Disconnect( void ) {
	la.yaw = la.pitch = 0.0f;
}

void CL_LookAround_Init( void ) {
	Cmd_AddCommand( "+lookaround", LA_Down_f, "Held: the mouse turns the camera round your character, who goes on facing the same way. Let go, it comes back behind" );
	Cmd_AddCommand( "-lookaround", LA_Up_f );
}
