/*
===========================================================================
Copyright (C) 1999-2005 Id Software, Inc.

This file is part of Quake III Arena source code.

Quake III Arena source code is free software; you can redistribute it
and/or modify it under the terms of the GNU General Public License as
published by the Free Software Foundation; either version 2 of the License,
or (at your option) any later version.

Quake III Arena source code is distributed in the hope that it will be
useful, but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with Quake III Arena source code; if not, write to the Free Software
Foundation, Inc., 51 Franklin St, Fifth Floor, Boston, MA  02110-1301  USA
===========================================================================
*/
// rs_timer.h -- the defrag timer of the playerState
//
// The demo recorder (rs_demo.c) and the challenge (rs_cmd_challenge.c) both
// read the stop edge and the value of the timer the game writes into the
// playerState stats.  The constants were defined twice and the value helper
// existed two times, so they live here once.

#ifndef RS_TIMER_H
#define RS_TIMER_H

#include "../qcommon/q_shared.h"

// defrag playerState stats, legacy rs_local.h
#define RS_TIMER_FLAGS			12
#define RS_TIMER_FLAG_ON		2
#define RS_TIMER_FLAG_START		4
#define RS_TIMER_FLAG_STOP		8
#define RS_TIMER_VAR_LO			7
#define RS_TIMER_VAR_HI			8

// legacy GetPlayerDefragTime(): TIMER_VAR_HI is the first and TIMER_VAR_LO the
// second short of a df_timer union whose int member is the mstime, so on a
// little endian host the LO stat is the high word.  The shift is unsigned, the
// value is a 32 bit mstime and not a negative int.
static inline int RS_TimerValue( const playerState_t *ps ) {
	unsigned int value = ( (unsigned int)( ps->stats[RS_TIMER_VAR_LO] & 0xffff ) << 16 ) |
		(unsigned int)( ps->stats[RS_TIMER_VAR_HI] & 0xffff );

	return (int)value;
}

#endif // RS_TIMER_H
