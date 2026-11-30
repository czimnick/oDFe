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
// rs_process.h -- process exit hook, safe to include outside the server

#ifndef RS_PROCESS_H
#define RS_PROCESS_H

// Included by code/server/server.h through rs_public.h and by
// qcommon/common.c, which has no client_t and must not pull in the full
// hook interface.  Once per process, called when the process really quits.
#if defined( USE_RECORDSYSTEM ) && defined( DEDICATED )

void RS_ProcessShutdown( void );

#else

#define RS_ProcessShutdown()	((void)0)

#endif

#endif // RS_PROCESS_H
