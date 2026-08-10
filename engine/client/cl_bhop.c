/*
cl_bhop.c - engine-side bunnyhop assist for SA (script-assisted) speedruns
Copyright (C) 2026 Xash3D FWGS contributors

This program is free software: you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation, either version 3 of the License, or
(at your option) any later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.
*/

#include "common.h"
#include "client.h"

// air speed cap used by PM_AirAccelerate in pm_shared
#define BHOP_AIR_SPEED_CAP	30.0f

// everything here is a cheat by design and stays dead unless the
// server allows cheats (sv_cheats 1), see CL_BHop_Allowed()
static CVAR_DEFINE_AUTO( cl_bhop, "0", FCVAR_CHEAT, "auto-bunnyhop: hold +jump to re-jump exactly on landing frames (requires sv_cheats 1)" );
static CVAR_DEFINE_AUTO( cl_bhop_autostrafe, "1", FCVAR_CHEAT, "steer wishdir to the optimal air-strafe angle while bunnyhopping (requires sv_cheats 1)" );

static struct
{
	float	prev_yaw;		// view yaw on the previous command, to detect mouse turn direction
	int	alt_side;			// zigzag toggle used when the player gives no turn input
} bhop;

/*
=================
CL_BHop_Allowed

All assists are hard-gated on sv_cheats 1. host.allow_cheats mirrors the
sv_cheats cvar which is force-synchronized from the server on remote games,
but query the cvar itself as the authoritative source.
=================
*/
static qboolean CL_BHop_Allowed( void )
{
	if( !Cvar_VariableInteger( "sv_cheats" ))
		return false;

	if( !cl_bhop.value )
		return false;

	if( cls.demoplayback || cls.spectator || cl.paused || cl.intermission )
		return false;

	if( cl.local.health <= 0 )
		return false;

	// don't interfere with ladders, noclip, flying, etc.
	if( cl.frames[cl.parsecountmod].playerstate[cl.playernum].movetype != MOVETYPE_WALK )
		return false;

	// let normal swim code work
	if( cl.local.waterlevel >= 2 )
		return false;

	return true;
}

/*
=================
CL_BHop_AutoStrafe

Optimal air-strafe: PM_AirAccelerate only adds speed while the projection
of velocity onto wishdir stays below the 30 ups air cap, so the best gain
per frame is achieved by holding wishdir at the angle theta from velocity
where cos( theta ) = ( L - A ) / speed, L = min( wishspeed, 30 ) and
A = airaccelerate * wishspeed * frametime.

Instead of touching viewangles (the mouse stays free for aiming), the
desired world-space wishdir is decomposed back into forwardmove/sidemove
relative to the current view. Turn direction follows strafe keys first,
then mouse turning, otherwise it zigzags to gain speed on a straight path.
=================
*/
static void CL_BHop_AutoStrafe( usercmd_t *cmd, float frametime )
{
	float	speed, wishspeed, accel;
	float	L, A, costheta, theta;
	float	velyaw, wishyaw, delta, turn;
	int	side;

	speed = sqrtf( cl.simvel[0] * cl.simvel[0] + cl.simvel[1] * cl.simvel[1] );

	// too slow to have a meaningful velocity direction, plain accel is optimal
	if( speed < 1.0f )
		return;

	wishspeed = cl.local.maxspeed > 0.0f ? cl.local.maxspeed : clgame.movevars.maxspeed;
	accel = clgame.movevars.airaccelerate;

	if( wishspeed <= 0.0f || accel <= 0.0f )
		return;

	L = Q_min( wishspeed, BHOP_AIR_SPEED_CAP );
	A = accel * wishspeed * frametime;

	costheta = bound( -1.0f, ( L - A ) / speed, 1.0f );
	theta = RAD2DEG( acosf( costheta ));

	// pick the turning side: strafe keys win, then mouse turn, else zigzag
	if( cmd->sidemove > 0.1f )
		side = -1; // +moveright, turn clockwise
	else if( cmd->sidemove < -0.1f )
		side = 1;  // +moveleft, turn counter-clockwise
	else
	{
		turn = cmd->viewangles[YAW] - bhop.prev_yaw;
		while( turn > 180.0f ) turn -= 360.0f;
		while( turn < -180.0f ) turn += 360.0f;

		if( turn > 0.1f ) side = 1;
		else if( turn < -0.1f ) side = -1;
		else side = ( bhop.alt_side ^= 1 ) ? 1 : -1;
	}

	velyaw = RAD2DEG( atan2f( cl.simvel[1], cl.simvel[0] ));
	wishyaw = velyaw + side * theta;

	// forwardmove = M * cos( delta ), sidemove = -M * sin( delta )
	// yields a wishdir at world yaw ( viewyaw + delta ) with magnitude M
	delta = DEG2RAD( wishyaw - cmd->viewangles[YAW] );

	cmd->forwardmove = cosf( delta ) * wishspeed;
	cmd->sidemove = -sinf( delta ) * wishspeed;
	cmd->upmove = 0.0f;
}

/*
=================
CL_BHop_ApplyMove

Called after the client dll has built the final usercmd. While +jump is
held: releases jump on airborne frames so pm_shared sees a fresh press
exactly on the landing frame (frame-perfect bunnyhop, friction never
applies), and runs the autostrafer while in the air.
=================
*/
void CL_BHop_ApplyMove( usercmd_t *cmd, float frametime )
{
	qboolean	onground, want_jump;

	if( !CL_BHop_Allowed( ))
	{
		bhop.prev_yaw = cmd->viewangles[YAW];
		return;
	}

	onground = ( cl.local.onground != -1 );
	want_jump = FBitSet( cmd->buttons, IN_JUMP ) ? true : false;

	if( want_jump && !onground )
	{
		ClearBits( cmd->buttons, IN_JUMP );

		if( cl_bhop_autostrafe.value )
			CL_BHop_AutoStrafe( cmd, frametime );
	}

	bhop.prev_yaw = cmd->viewangles[YAW];
}

/*
=================
CL_BHop_PredictJumpBoost

Client-side mirror of SV_BHop_JumpBoost (see sv_pmove.c) so prediction
doesn't produce a correction snap on every jump in local games. Conditions
must match the server exactly: boost fires once per ground-to-air
transition caused by an actual jump.
=================
*/
void CL_BHop_PredictJumpBoost( const local_state_t *from, local_state_t *to, const usercmd_t *cmd )
{
	float	gain = Cvar_VariableValue( "sv_bhop_jumpboost" );

	if( gain <= 0.0f || !Cvar_VariableInteger( "sv_cheats" ))
		return;

	if( !FBitSet( from->client.flags, FL_ONGROUND ) || FBitSet( to->client.flags, FL_ONGROUND ))
		return;

	if( !FBitSet( cmd->buttons, IN_JUMP ) || to->client.velocity[2] <= 0.0f )
		return;

	if( to->client.waterlevel >= 2 || to->playerstate.movetype != MOVETYPE_WALK )
		return;

	gain = Q_min( gain, 1.0f );
	to->client.velocity[0] *= 1.0f + gain;
	to->client.velocity[1] *= 1.0f + gain;
}

/*
=================
CL_BHop_Init
=================
*/
void CL_BHop_Init( void )
{
	Cvar_RegisterVariable( &cl_bhop );
	Cvar_RegisterVariable( &cl_bhop_autostrafe );
}
