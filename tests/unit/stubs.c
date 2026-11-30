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
// stubs.c -- the engine symbols the record system files reference, so the
// pure helpers can be linked and tested without a server.  The test never calls
// a function that would reach one of these.

#include "../../code/recordsystem/rs_local.h"
#include "stubs.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

serverStatic_t	svs;
server_t		sv;
// the map name cvar rs_cmdlib.c RS_CurrentMapName() reads
cvar_t			*sv_mapname;

int Cvar_VariableIntegerValue( const char *var_name ) {
	(void)var_name;
	return -1;
}

void QDECL SV_SendServerCommand( client_t *cl, const char *fmt, ... ) {
	char	message[1024];
	va_list	argptr;

	(void)cl;
	va_start( argptr, fmt );
	Q_vsnprintf( message, sizeof( message ), fmt, argptr );
	va_end( argptr );
}

void QDECL Com_Printf( const char *fmt, ... ) {
	va_list	argptr;

	va_start( argptr, fmt );
	vprintf( fmt, argptr );
	va_end( argptr );
}

void NORETURN FORMAT_PRINTF(2, 3) QDECL Com_Error( errorParm_t level, const char *fmt, ... ) {
	va_list	argptr;

	(void)level;
	va_start( argptr, fmt );
	vprintf( fmt, argptr );
	va_end( argptr );
	abort();
}

float Q_atof( const char *str ) {
	return (float)atof( str );
}

int Cmd_Argc( void ) {
	return 0;
}

const char *Cmd_Argv( int arg ) {
	(void)arg;
	return "";
}

// rs_cmdlib.c RS_HeavyCommandAllow() reads the engine clock, the test sets it
int rs_clock_ms;

int Sys_Milliseconds( void ) {
	return rs_clock_ms;
}

void RS_Log( const char *fmt, ... ) {
	(void)fmt;
}

qboolean Sys_RandomBytes( byte *string, int len ) {
	memset( string, 0, len );
	return qtrue;
}

// the engine side of the HTTP backend (rs_http_status.c) and the curl transport
// (rs_http_curl.c) are not linked into the unit tests
qboolean RS_HttpStatusSetup( void ) {
	return qtrue;
}

void RS_HttpStatusShutdown( void ) {
}

void RS_HttpStatusFrame( void ) {
}

void RS_HttpStatusMapStart( void ) {
}

void RS_HttpStatusPrint( void ) {
}

void RS_HttpCurlThreadEnd( void ) {
}
