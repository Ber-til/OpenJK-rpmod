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

// cl_deflect.cpp -- your own deflections, shown to you. Stopping a blaster bolt with the saber plays an
// animation of 2 frames, which the server lets go of after 49 ms. The others are drawn as the server
// has them, so it's seen on them; you're drawn as your game predicts you, ahead of the server by your
// ping, so with more than 50 ms of it your own is over before it's ever drawn. Here the cgame is given
// it with time enough left for the prediction to run through, and some to be seen. Between two
// snapshots the server can both start one and let go of it: then the snapshot only had the block it
// was about to play (saberBlocked), and the animation is worked out from that as the server does

#include "client.h"
#include "game/bg_public.h"

#define DF_HOLD_MS	150		// how long it stays on: about as long as it's seen on the others

static cvar_t *cl_deflectAnims;

static struct {
	int			snapshot;		// the last one looked at
	int			serverTime;
	qboolean	coming;			// it had one about to be played in it
	qboolean	reflecting;		// it had a deflection in it, this one:
	int			rawAnim;
	qboolean	rawFlip;
	int			end;			// cls.realtime: shown until then
	int			anim;
	qboolean	flip;
} df;

// the torso's animations for stopping something with the saber: single, dual, staff
static qboolean DF_ParryAnim( int anim ) {
	return (qboolean)( ( anim >= BOTH_P1_S1_T_ && anim <= BOTH_P1_S1_BR )
		|| ( anim >= BOTH_P6_S6_T_ && anim <= BOTH_P6_S6_BR )
		|| ( anim >= BOTH_P7_S7_T_ && anim <= BOTH_P7_S7_BR ) );
}

static qboolean DF_Reflecting( int saberMove ) {
	return (qboolean)( saberMove == LS_READY || ( saberMove >= LS_REFLECT_UP && saberMove <= LS_REFLECT_LL ) );
}

// the one the server is about to play, 0 for none (PM_WeaponLightsaber and PM_SetSaberMove)
static int DF_ComingAnim( const playerState_t *ps ) {
	int anim, set = 0;

	switch ( ps->saberBlocked ) {
	case BLOCKED_UPPER_RIGHT_PROJ:	anim = BOTH_P1_S1_TL; break;
	case BLOCKED_UPPER_LEFT_PROJ:	anim = BOTH_P1_S1_TR; break;
	case BLOCKED_LOWER_RIGHT_PROJ:	anim = BOTH_P1_S1_BR; break;
	case BLOCKED_LOWER_LEFT_PROJ:	return BOTH_P1_S1_BL;	// the game has it the same for every style
	case BLOCKED_TOP_PROJ:			anim = BOTH_P1_S1_T_; break;
	default:						return 0;
	}
	if ( ps->fd.saberAnimLevel == SS_STAFF )
		set = BOTH_P7_S7_T_ - BOTH_P1_S1_T_;
	else if ( ps->fd.saberAnimLevel == SS_DUAL )
		set = BOTH_P6_S6_T_ - BOTH_P1_S1_T_;
	return anim + set;
}

static void DF_Start( int anim, qboolean flip ) {
	// a bolt stopped the same way while the last one's still shown: the flip starts it over
	df.flip = ( cls.realtime < df.end && anim == df.anim ) ? (qboolean)!df.flip : flip;
	df.anim = anim;
	df.end = cls.realtime + DF_HOLD_MS;
}

// a snapshot on its way to the cgame (its own copy)
void CL_Deflect_SnapPlayer( playerState_t *ps, int snapshotNum, int serverTime ) {
	const usercmd_t *cmd = &cl.cmds[cl.cmdNumber & CMD_MASK];
	int left;

	if ( !cl_deflectAnims->integer || clc.demoplaying || ps->clientNum != clc.clientNum || ( ps->pm_flags & PMF_FOLLOW )
		|| ps->pm_type != PM_NORMAL || ps->weapon != WP_SABER || ps->m_iVehicleNum ) {
		Com_Memset( &df, 0, sizeof( df ) );
		return;
	}
	if ( snapshotNum < df.snapshot || serverTime < df.serverTime )
		Com_Memset( &df, 0, sizeof( df ) );	// another map or server

	if ( snapshotNum != df.snapshot ) {
		// the move's back to ready at once, with the animation still on; a parry of another saber has its own move
		const qboolean reflecting = (qboolean)( DF_Reflecting( ps->saberMove )
			&& ps->torsoTimer > 0 && DF_ParryAnim( ps->torsoAnim ) );
		const int coming = DF_ComingAnim( ps );

		df.snapshot = snapshotNum;
		df.serverTime = serverTime;
		if ( coming )
			DF_Start( coming, ps->torsoFlip );
		else if ( reflecting && ( ps->torsoAnim != df.rawAnim || ps->torsoFlip != df.rawFlip )
			&& !( df.coming && ps->torsoAnim == df.anim ) )	// already on since the last snapshot
			DF_Start( ps->torsoAnim, ps->torsoFlip );
		df.coming = (qboolean)( coming != 0 );
		df.reflecting = reflecting;
		df.rawAnim = ps->torsoAnim;
		df.rawFlip = ps->torsoFlip;
	}

	left = df.end - cls.realtime;
	if ( left <= 0 )
		return;
	// something else since: a swing, a roll, a Force power, an emote, another weapon on its way
	if ( !df.reflecting && !df.coming && ( !DF_Reflecting( ps->saberMove ) || ps->torsoTimer > 0 ) ) {
		df.end = 0;
		return;
	}
	if ( cmd->weapon != ps->weapon || ( ps->saberBlocked && !df.coming ) || ps->weaponTime > 0 || ps->forceHandExtend != HANDEXTEND_NONE )
		return;

	ps->saberBlocked = BLOCKED_NONE;
	ps->torsoAnim = df.anim;
	ps->torsoFlip = df.flip;
	// the prediction takes off what's between the server's last word of you and your last command
	ps->torsoTimer = left + Com_Clampi( 0, 1000, cmd->serverTime - ps->commandTime );
}

void CL_Deflect_Init( void ) {
	cl_deflectAnims = Cvar_Get( "cl_deflectAnims", "1", CVAR_ARCHIVE_ND, "Show your own saber's deflections of blaster bolts, which your ping hides from you" );
}
