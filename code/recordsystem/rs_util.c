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
// rs_util.c -- console output, cheat log and time strings of the legacy
// rs_utils.c, main thread only

#include "rs_local.h"

#include <stdarg.h>
#include <stdlib.h>

#if defined( USE_RECORDSYSTEM ) && defined( DEDICATED )

// legacy g_cheatlog_handle, opened with FS_APPEND_SYNC.  The engine file
// system also creates the mod directory, which does not exist yet when
// RS_Init runs before the first map.
static fileHandle_t	rs_cheat_log = FS_INVALID_HANDLE;


/*
===============
RS_BuildOSPath

The legacy opened its policy files relative to the process working directory.
They live in the mod directory now, the same place the engine writes to.
baseCvar is "fs_homepath" for the files the server writes and "fs_basepath"
for the fallback read a deployment that ships a file next to the engine needs.
===============
*/
void RS_BuildOSPath( char *buf, int size, const char *baseCvar, const char *qpath ) {
	Q_strncpyz( buf, FS_BuildOSPath( Cvar_VariableString( baseCvar ), NULL, qpath ), size );
}


/*
===============
RS_RewriteColors

Console colours: ^0 is black and invisible on the dark console, the full
version that RS_Printf() uses also turns ^9 into white and ^8 into red.
===============
*/
static void RS_RewriteColors( char *text, qboolean full ) {
	int i;

	for ( i = 0; text[i] != '\0' && text[i + 1] != '\0'; i++ ) {
		if ( text[i] != '^' ) {
			continue;
		}
		if ( text[i + 1] == '0' || ( full && text[i + 1] == '9' ) ) {
			text[i + 1] = '7';
		} else if ( full && text[i + 1] == '8' ) {
			text[i + 1] = '1';
		}
	}
}


// the legacy RS_ModPrintf() mapping, used for the web status output
void RS_ColorZeroToWhite( char *text ) {
	RS_RewriteColors( text, qfalse );
}


/*
===============
RS_Printf

Console output of every record system command.  The legacy prefix is kept.
===============
*/
void RS_Printf( const char *fmt, ... ) {
	char	input[1024];
	va_list	argptr;

	va_start( argptr, fmt );
	Q_vsnprintf( input, sizeof( input ), fmt, argptr );
	va_end( argptr );

	RS_RewriteColors( input, qtrue );

	Com_Printf( "%s%u> %s^7", RS_PRINT_PREFIX, (unsigned int)time( NULL ), input );
}


/*
===============
RS_CheatLogInit / RS_CheatLogShutdown

legacy rs_init.c opened the cheat log in the mod directory through the engine
filesystem, RS_Shutdown closed it again.  The file name comes from the data
backend (RS_DataCheatLogName).
===============
*/
void RS_CheatLogInit( void ) {
	char name[MAX_QPATH];

	RS_CheatLogShutdown();

	// the backend names the file, or has no cheat log
	if ( !RS_DataCheatLogName( name, sizeof( name ) ) ) {
		return;
	}
	rs_cheat_log = FS_FOpenFileAppend( name );
	if ( rs_cheat_log == FS_INVALID_HANDLE ) {
		Com_Printf( "^1RecordSystem: cannot open %s for writing^7\n", name );
	}
}

void RS_CheatLogShutdown( void ) {
	if ( rs_cheat_log != FS_INVALID_HANDLE ) {
		FS_FCloseFile( rs_cheat_log );
		rs_cheat_log = FS_INVALID_HANDLE;
	}
}


void RS_LogCheat( const char *fmt, ... ) {
	char	input[1024];
	va_list	argptr;

	if ( rs_cheat_log == FS_INVALID_HANDLE ) {
		return;
	}

	va_start( argptr, fmt );
	Q_vsnprintf( input, sizeof( input ), fmt, argptr );
	va_end( argptr );

	FS_Write( input, (int)strlen( input ), rs_cheat_log );
}


/*
===============
RS_TimeISO

legacy uTime2Iso(): "YYYY-MM-DD HH:MM:SS" in local time, one static buffer.
===============
*/
const char *RS_TimeISO( time_t when ) {
	static char	output[64];
	struct tm	*timeinfo;

	timeinfo = localtime( &when );
	if ( timeinfo == NULL ) {
		return "0000-00-00 00:00:00";
	}
	Com_sprintf( output, sizeof( output ), "%04i-%02i-%02i %02i:%02i:%02i",
		timeinfo->tm_year + 1900, timeinfo->tm_mon + 1, timeinfo->tm_mday,
		timeinfo->tm_hour, timeinfo->tm_min, timeinfo->tm_sec );
	return output;
}


/*
===============
RS_DelayToString

legacy uDelay2Delay() printed the hour of the day of a *delay* and subtracted
one hour "to fix UTC", which was wrong for every delay of a day or more.  The
delay is formatted directly now; the wording is unchanged.
===============
*/
const char *RS_DelayToString( time_t seconds ) {
	static char	output[64];
	time_t		hours, minutes;

	if ( seconds < 0 ) {
		seconds = 0;
	}
	hours = seconds / 3600;
	minutes = ( seconds % 3600 ) / 60;
	Com_sprintf( output, sizeof( output ), "%02i hours, %02i minutes, %02i seconds",
		(int)hours, (int)minutes, (int)( seconds % 60 ) );
	return output;
}


/*
===============
RS_IsoToTime

legacy Iso2uTime(): accepts "YYYY-MM-DD", "YYYY-MM-DD HH:MM" and
"YYYY-MM-DD HH:MM:SS" in local time.  0 means "not a valid timestamp", the
legacy code used the same value for a parse error and for 1970.
===============
*/
time_t RS_IsoToTime( const char *text ) {
	struct tm	timeinfo;
	unsigned int year = 0, month = 1, day = 1;
	unsigned int hour = 0, minute = 0, second = 0;
	int			fields;

	if ( text == NULL ) {
		return 0;
	}

	fields = sscanf( text, "%u-%u-%u %u:%u:%u", &year, &month, &day, &hour, &minute, &second );
	if ( fields != 6 ) {
		fields = sscanf( text, "%u-%u-%u %u:%u", &year, &month, &day, &hour, &minute );
		if ( fields != 5 ) {
			fields = sscanf( text, "%u-%u-%u", &year, &month, &day );
			if ( fields != 3 ) {
				return 0;
			}
		}
	}

	if ( year < 2009 || month < 1 || month > 12 || day < 1 || day > 31 ||
		hour > 23 || minute > 59 || second > 59 ) {
		return 0;
	}

	memset( &timeinfo, 0, sizeof( timeinfo ) );
	// -1: let mktime() decide whether daylight saving time is in effect
	timeinfo.tm_isdst = -1;
	timeinfo.tm_year = (int)year - 1900;
	timeinfo.tm_mon = (int)month - 1;
	timeinfo.tm_mday = (int)day;
	timeinfo.tm_hour = (int)hour;
	timeinfo.tm_min = (int)minute;
	timeinfo.tm_sec = (int)second;

	return mktime( &timeinfo );
}

#endif // USE_RECORDSYSTEM && DEDICATED
