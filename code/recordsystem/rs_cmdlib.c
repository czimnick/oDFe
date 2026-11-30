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
// rs_cmdlib.c -- helpers shared by the ported "!cmd" modules

#include "rs_local.h"
#include "rs_cmdlib.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

#if defined( USE_RECORDSYSTEM ) && defined( DEDICATED )

// recipient marker of one collected reply line
#define RS_REPLY_PLAYER		'P'
#define RS_REPLY_ALL		'A'

// the legacy user match list, time.c:11-13
#define RS_USER_MATCHES_LINE1	"print \"\n^3  Matched Users (^1%s^3)^7\n\""
#define RS_USER_MATCHES_HR		"print \"^5-----------------------------------------------------------------^7\n\""
#define RS_USER_MATCHES_PLACE	"print \" ^3%3i ^7%-*s ^7%-20s  ^7(^3id %i^7) ^7\n\""
#define RS_USER_MATCHES_COL		22		// legacy MAX_COL_NICK_LENGTH

// A formatted server command is short, a longer one is cut instead of eating
// the whole reply buffer.  SV_SendServerCommand() silently drops a command
// above 1022 characters, so a line has to stay below that.
#define RS_REPLY_LINE_LEN	1022

// exact message of modules/login/login.c and modules/logout/logout.c
#define RS_DATA_UNAVAILABLE_ERROR	"print \"^1-> ^2can't reach the record service.^7\n^1-> ^2Contact an admin, please!^7\n\""


/*
===============
RS_CommandDBErrorReply

The legacy modules printed this text themselves whenever their data connection failed.
===============
*/
void RS_CommandDBErrorReply( client_t *cl ) {
	SV_SendServerCommand( cl, RS_DATA_UNAVAILABLE_ERROR );
}


/*
===============
RS_HeavyCommandAllow / RS_HeavyCommandFinished

Main thread only, one state per command class: "running" while the job is in
flight, "slow_at" when the last run was expensive.

A second command of a class answers the busy text while the first one runs, so
one heavy call per class reaches the API at a time.  A run that took
RS_CMDLIB_HEAVY_SLOW ms or more closes its class for
RS_CMDLIB_HEAVY_COOLDOWN ms after it ended.  A completion that never came (a
session reset drops queued and running jobs) must not block the class for ever,
so a running job older than RS_CMDLIB_HEAVY_STALE is ignored.

The Sys_Milliseconds() wrap after ~24.8 days fails the "now >= start" tests and
lets a command through early, which is the harmless direction.
===============
*/
static struct {
	qboolean	running;
	int			started;
	int			slow_at;	// 0 = the last run was not slow
} rs_heavy[RS_HEAVY_COUNT];


qboolean RS_HeavyCommandAllow( rs_heavycmd_t cmd ) {
	int now;

	if ( cmd < 0 || cmd >= RS_HEAVY_COUNT ) {
		return qtrue;
	}
	if ( Cvar_VariableIntegerValue( "rs_test_commands" ) > 0 ) {
		// the end-to-end tests type commands in quick succession; the guard is about load, not
		// about what a command answers
		return qtrue;
	}

	now = Sys_Milliseconds();

	if ( rs_heavy[cmd].running ) {
		if ( now >= rs_heavy[cmd].started && now - rs_heavy[cmd].started < RS_CMDLIB_HEAVY_STALE ) {
			return qfalse;
		}
		rs_heavy[cmd].running = qfalse;
	}

	if ( rs_heavy[cmd].slow_at != 0 && now >= rs_heavy[cmd].slow_at &&
		now < rs_heavy[cmd].slow_at + RS_CMDLIB_HEAVY_COOLDOWN ) {
		return qfalse;
	}

	rs_heavy[cmd].running = qtrue;
	rs_heavy[cmd].started = now;
	return qtrue;
}


void RS_HeavyCommandFinished( rs_heavycmd_t cmd ) {
	int now;

	if ( cmd < 0 || cmd >= RS_HEAVY_COUNT || !rs_heavy[cmd].running ) {
		return;
	}

	now = Sys_Milliseconds();
	rs_heavy[cmd].running = qfalse;
	if ( now >= rs_heavy[cmd].started && now - rs_heavy[cmd].started >= RS_CMDLIB_HEAVY_SLOW ) {
		rs_heavy[cmd].slow_at = now;
	}
}


/*
===============
RS_MStimeToDFTime

The legacy mstime_to_dftime() of sdk/modules.c, but into the caller's buffer.
===============
*/
void RS_MStimeToDFTime( int mstime, int opt, char *buf, int size ) {
	int			a, b, c;
	const char	*sign;

	if ( buf == NULL || size <= 0 ) {
		return;
	}

	a = mstime / 60000;
	b = ( mstime % 60000 ) / 1000;
	c = ( mstime % 60000 ) % 1000;

	if ( opt == 1 ) {
		sign = "-";
	} else if ( opt == 2 ) {
		sign = "+";
	} else {
		sign = "";
	}

	if ( a == 0 ) {
		if ( b == 0 ) {
			Com_sprintf( buf, size, "%s0:%.3d", sign, c );
		} else {
			Com_sprintf( buf, size, "%s%d:%.3d", sign, b, c );
		}
	} else {
		Com_sprintf( buf, size, "%s%d:%.2d:%.3d", sign, a, b, c );
	}
}


/*
===============
RS_AtoiDFTime

Reads one number of a df time.  The legacy version subtracted '0' from every
character, so "1:2x3" produced a number built from 'x' as well.  Here it stops
at the first character that is not a digit and clamps the value, the index is
still advanced to the delimiter so the caller keeps its position.
===============
*/
int RS_AtoiDFTime( const char *dftime, int *index ) {
	int value = 0;
	int i = *index;

	while ( dftime[i] >= '0' && dftime[i] <= '9' ) {
		if ( value <= 999999 ) {
			value = value * 10 + ( dftime[i] - '0' );
		}
		i++;
	}

	*index = i;
	return value;
}


/*
===============
RS_IsDFTime

Digits with at most two ':' or '.' separators.  The legacy atoi_dftime() read
every character as a digit, so "!ranktime 1x2y3" produced a rank of a time that
was never run.
===============
*/
static qboolean RS_IsDFTime( const char *dftime ) {
	int separators = 0;

	if ( dftime == NULL || dftime[0] == '\0' ) {
		return qfalse;
	}

	for ( ; *dftime != '\0'; dftime++ ) {
		if ( *dftime >= '0' && *dftime <= '9' ) {
			continue;
		}
		if ( *dftime != ':' && *dftime != '.' ) {
			return qfalse;
		}
		if ( ++separators > 2 ) {
			return qfalse;
		}
	}
	return qtrue;
}


/*
===============
RS_DFTimeToMStime

dftime_to_mstime() of sdk/modules.c: at most three numbers separated by ':' and
'.', the third one is milliseconds.  A string that is not a time, or a time
longer than any defrag run, returns 0.
===============
*/
int RS_DFTimeToMStime( const char *dftime ) {
	int i = 0;
	int a, b, c;

	if ( !RS_IsDFTime( dftime ) ) {
		return 0;
	}

	a = RS_AtoiDFTime( dftime, &i );
	if ( dftime[i] == ':' || dftime[i] == '.' ) {
		i++;
	}

	b = RS_AtoiDFTime( dftime, &i );
	if ( dftime[i] == ':' || dftime[i] == '.' ) {
		i++;
	}

	if ( dftime[i] == '\0' ) {
		if ( a > 30000 ) {
			return 0;
		}
		return a * 1000 + b;
	}

	c = RS_AtoiDFTime( dftime, &i );

	// no defrag time is longer than 30000 minutes and the third number of a
	// mm:ss.mmm time is a millisecond count
	if ( a > 30000 || c > 999 ) {
		return 0;
	}

	return a * 60000 + b * 1000 + c;
}


/*
===============
RS_PhysicModeString

The 12 line block that was copied into 15 modules.
===============
*/
void RS_PhysicModeString( int physic, int mode, char *buf, int size ) {
	if ( buf == NULL || size <= 0 ) {
		return;
	}

	if ( physic == 1 ) {
		if ( mode > 0 ) {
			Com_sprintf( buf, size, "cpm.%i", mode );
		} else {
			Q_strncpyz( buf, "cpm", size );
		}
	} else {
		if ( mode > 0 ) {
			Com_sprintf( buf, size, "vq3.%i", mode );
		} else {
			Q_strncpyz( buf, "vq3", size );
		}
	}
}


/*
===============
RS_InitCommonArgs / RS_ParseCommonArgs

The argument loop of who/top/time/... .  The legacy versions differed by a few
stack overflows (who.c:52, find.c:90) and by the "mode" variants of top, the
common denominator is here.
===============
*/
void RS_InitCommonArgs( rs_cmdargs_t *args, int physic, int mode, int page ) {
	memset( args, 0, sizeof( *args ) );
	args->physic = physic;
	args->mode = mode;
	args->page = page > 0 ? page : RS_CMDLIB_PAGE;
}


static void RS_ParseModeNumber( rs_cmdargs_t *args, const char *digit, int physic ) {
	if ( digit[0] >= '1' && digit[0] <= '7' ) {
		args->mode = digit[0] - '0';
		if ( physic >= 0 ) {
			args->physic = physic;
		}
		args->ruleset = qtrue;
	}
}


static void RS_ParsePositional( rs_cmdargs_t *args, const char *word ) {
	if ( args->count < RS_CMDLIB_ARGS ) {
		Q_strncpyz( args->arg[args->count], word, RS_CMDLIB_ARG_LEN );
		args->count++;
	}
}


void RS_ParseCommonArgs( const char *const *argv, int argvCount, rs_cmdargs_t *args ) {
	int i;

	for ( i = 0; i < argvCount; i++ ) {
		const char *word = argv[i];
		int page;

		if ( word == NULL || word[0] == '\0' ) {
			continue;
		}

		if ( !Q_stricmp( word, "vq3" ) ) {
			args->physic = 0;
			args->mode = -1;
			args->ruleset = qtrue;
		} else if ( !Q_stricmp( word, "cpm" ) ) {
			args->physic = 1;
			args->mode = -1;
			args->ruleset = qtrue;
		} else if ( !Q_stricmpn( word, "vq3.", 4 ) ) {
			RS_ParseModeNumber( args, word + 4, 0 );
		} else if ( !Q_stricmpn( word, "cpm.", 4 ) ) {
			RS_ParseModeNumber( args, word + 4, 1 );
		} else if ( !Q_stricmpn( word, "mode.", 5 ) ) {
			if ( word[5] >= '1' && word[5] <= '7' ) {
				RS_ParseModeNumber( args, word + 5, -1 );
			} else {
				// a bare "mode." is no ruleset word, "!popular mode" is a kind
				RS_ParsePositional( args, word );
			}
		} else if ( !Q_stricmpn( word, "mode", 4 ) ) {
			if ( word[4] >= '1' && word[4] <= '7' ) {
				RS_ParseModeNumber( args, word + 4, -1 );
			} else {
				RS_ParsePositional( args, word );
			}
		} else if ( !Q_stricmp( word, "show" ) ) {
			args->show = qtrue;
		} else if ( !Q_stricmp( word, "more" ) ) {
			args->more++;
			args->startat = args->more * args->page;
		} else if ( !Q_stricmpn( word, "startat", 7 ) ) {
			page = atoi( word + 7 );
			// legacy: (atoi(substr) - 1 > 0) && (atoi(substr) < 3000)
			if ( page > 1 && page < 3000 ) {
				args->startat = page - 1;
			}
		} else {
			RS_ParsePositional( args, word );
		}
	}
}


int RS_CmdArgv( int firstArg, const char **argv, int maxArgs ) {
	int argc = Cmd_Argc();
	int count = 0;
	int i;

	for ( i = firstArg; i < argc && count < maxArgs; i++ ) {
		argv[count++] = Cmd_Argv( i );
	}
	return count;
}


qboolean RS_ParseInt( const char *text, int min, int max, int *value ) {
	char	*end;
	long	parsed;

	if ( text == NULL || value == NULL ) {
		return qfalse;
	}
	if ( text[0] < '0' || text[0] > '9' ) {
		return qfalse;
	}

	errno = 0;
	parsed = strtol( text, &end, 10 );
	if ( end == text || *end != '\0' || errno == ERANGE || parsed < min || parsed > max ) {
		return qfalse;
	}
	*value = (int)parsed;
	return qtrue;
}


int RS_PagingClamp( int startat, int rows ) {
	if ( startat > 0 && rows <= 0 ) {
		return 0;
	}
	return startat;
}


int RS_PageStartat( const char *word, int pageSize, int startat ) {
	int page;

	if ( word == NULL || pageSize <= 0 || Q_stricmpn( word, "page", 4 ) ) {
		return startat;
	}

	page = atoi( word + 4 );
	if ( page > 1 && page < RS_CMDLIB_MAX_PAGE ) {
		return pageSize * ( page - 1 );
	}
	return startat;
}


qboolean RS_RateValueValid( int value ) {
	return ( value >= RS_CMDLIB_RATE_MIN && value <= RS_CMDLIB_RATE_MAX ) ? qtrue : qfalse;
}


const char *RS_NullStr( const char *text ) {
	return text != NULL ? text : "";
}


int RS_LikeEscape( const char *in, char *out, int size ) {
	int i = 0;

	if ( in == NULL || out == NULL || size <= 0 ) {
		return -1;
	}

	while ( *in != '\0' ) {
		char c = *in++;

		if ( c == '!' || c == '%' || c == '_' ) {
			if ( i + 1 >= size ) {
				return -1;
			}
			out[i++] = '!';
		}
		if ( i + 1 >= size ) {
			return -1;
		}
		out[i++] = c;
	}

	out[i] = '\0';
	return i;
}


void RS_ChatEscape( const char *in, char *out, int size ) {
	int i = 0;

	if ( out == NULL || size <= 0 ) {
		return;
	}

	if ( in != NULL ) {
		while ( *in != '\0' && i < size - 1 ) {
			char c = *in++;

			if ( c == '"' ) {
				c = '\'';
			} else if ( (unsigned char)c < 32 || c == 127 ) {
				// the legacy code pasted the raw text into a single line server
				// command, a newline ended it early
				continue;
			}
			out[i++] = c;
		}
	}
	out[i] = '\0';
}


/*
===============
RS_MapNameClean

The legacy modules pasted the raw argument into a request and into a print
format, so a map word could carry a quote or a control character into the
server command.  Map names are lower case on the servers; _ - . + # and []
are part of real names and stay.
===============
*/
int RS_MapNameClean( const char *in, char *out, int size ) {
	int len = 0;

	if ( out == NULL || size <= 0 ) {
		return 0;
	}

	while ( in != NULL && *in != '\0' && len < size - 1 ) {
		unsigned char c = (unsigned char)*in++;

		if ( c < 32 || c == 127 ) {
			continue;
		}
		if ( c == '\'' || c == '"' || c == '\\' || c == '%' ) {
			continue;
		}
		if ( c >= 'A' && c <= 'Z' ) {
			c = (unsigned char)( c - 'A' + 'a' );
		}
		out[len++] = (char)c;
	}

	out[len] = '\0';
	return len;
}


/*
===============
RS_CurrentMapName / RS_CurrentMode

The legacy GetCurrentMap() read the "mapname" serverinfo key and
GetCurrentMode() the defrag_mode cvar, both from the game module.  Both are
main thread only, a job gets the value it needs copied into its data.
===============
*/
void RS_CurrentMapName( char *buf, int size ) {
	if ( buf == NULL || size <= 0 ) {
		return;
	}
	if ( sv_mapname == NULL ) {
		buf[0] = '\0';
		return;
	}
	RS_MapNameClean( sv_mapname->string, buf, size );
}


int RS_CurrentPhysic( void ) {
	return Cvar_VariableIntegerValue( "df_promode" );
}


int RS_CurrentMode( void ) {
	return Cvar_VariableIntegerValue( "defrag_mode" );
}


/*
===============
RS_DiffString

The legacy code computed the distance to the record of the ruleset in every
record module with the same abs() expression:

  dif = (mstime - record) < 0 ? (record - mstime) : (mstime - record);
===============
*/
void RS_DiffString( int mstime, int record, int opt, char *buf, int size ) {
	int dif = mstime - record;

	if ( dif < 0 ) {
		dif = -dif;
	}
	RS_MStimeToDFTime( dif, opt, buf, size );
}


/*
===============
RS_DateString

The legacy "!top detail" called gmtime( (const time_t *)&epoch ) where epoch
was an int, which reads past the int and is undefined behaviour on a 64 bit
time_t.  gmtime() also returns one static buffer that the worker threads share;
the reentrant form is used here.
===============
*/
static void RS_DateStringOffset( int timestamp, int offset, const char *suffix,
	char *buf, int size ) {
	time_t		when;
	struct tm	tm;
	qboolean	ok = qfalse;

	if ( buf == NULL || size <= 0 ) {
		return;
	}
	buf[0] = '\0';
	if ( timestamp <= 0 ) {
		return;
	}

	when = (time_t)( timestamp + offset );
#if defined( _WIN32 )
	ok = ( gmtime_s( &tm, &when ) == 0 ) ? qtrue : qfalse;
#else
	ok = ( gmtime_r( &when, &tm ) != NULL ) ? qtrue : qfalse;
#endif
	if ( !ok ) {
		return;
	}

	Com_sprintf( buf, size, "%04i-%02i-%02i %02i:%02i%s",
		tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday, tm.tm_hour, tm.tm_min, suffix );
}


void RS_DateString( int timestamp, char *buf, int size ) {
	RS_DateStringOffset( timestamp, 0, "", buf, size );
}


/*
===============
RS_DateStringCet

The date of the record lists of modules/user/user.c and modules/my/my.c:

  time_t t = atoi( fetch[4] ) + 7200;   // +0200 for cet
  strftime( timestamp, 30, "%Y-%m-%d %H:%M cet", gmtime( &t ) );

so it is the UTC time two hours ahead with the literal zone name behind it,
not the local time of the server.
===============
*/
void RS_DateStringCet( int timestamp, char *buf, int size ) {
	RS_DateStringOffset( timestamp, 7200, " cet", buf, size );
}


/*
===============
RS_TopRowText

The two row formats of modules/top/top.c.  The record holder has no distance
column and gets the narrow line; every other row has the red distance and the
date/country column.
===============
*/
static int RS_FormatInto( char *buf, int size, const char *fmt, ... ) FORMAT_PRINTF( 3, 4 );

static int RS_FormatInto( char *buf, int size, const char *fmt, ... ) {
	va_list argptr;
	int		len;

	va_start( argptr, fmt );
	len = Q_vsnprintf( buf, size, fmt, argptr );
	va_end( argptr );
	return len;
}


int RS_TopRowText( char *buf, int size, int position, const char *country,
	int colNick, const char *visname, const char *recordColor,
	const char *dftime, const char *diff, const char *date, qboolean firstPlace ) {
	int len;

	if ( buf == NULL || size <= 0 ) {
		return -1;
	}

	if ( firstPlace ) {
		len = RS_FormatInto( buf, size, "print \"^3 %3i. ^7%s%-*s^3%s %9s ^3%32s ^7\n\"",
			position, RS_NullStr( country ), colNick, RS_NullStr( visname ),
			RS_NullStr( recordColor ), RS_NullStr( dftime ), RS_NullStr( date ) );
	} else {
		len = RS_FormatInto( buf, size, "print \"^3 %3i. ^7%s%-*s^3%s %9s^7  ^1%10s ^3%20s^7\n\"",
			position, RS_NullStr( country ), colNick, RS_NullStr( visname ),
			RS_NullStr( recordColor ), RS_NullStr( dftime ), RS_NullStr( diff ),
			RS_NullStr( date ) );
	}

	if ( len < 0 || len >= size ) {
		return -1;
	}
	return len;
}


/*
===============
RS_PopularBarLen

modules/popular/popular.c computed ((double)count / (double)maxcount) * 100 / 10
without checking maxcount == 0 first.  A grouped count is never below one, but
the guard costs nothing and the result is capped to the ten character bar.
===============
*/
int RS_PopularBarLen( int count, int maxCount ) {
	int len;

	if ( maxCount <= 0 || count <= 0 ) {
		return 0;
	}
	len = count * 10 / maxCount;
	if ( len > 10 ) {
		len = 10;
	}
	if ( len < 0 ) {
		len = 0;
	}
	return len;
}


/*
===============
RS_PopularDays

The time range words of modules/popular/popular.c.  The legacy code compared
"last" by prefix and read the days with strncpy into a char[4]; a day count is
capped here.
===============
*/
qboolean RS_PopularDays( const char *word, int *days ) {
	char	*end;
	long	value;

	if ( word == NULL || days == NULL ) {
		return qfalse;
	}

	if ( !Q_stricmp( word, "alltime" ) || !Q_stricmp( word, "all" ) ) {
		*days = 0;
		return qtrue;
	}
	if ( !Q_stricmp( word, "lastday" ) ) {
		*days = 1;
		return qtrue;
	}
	if ( !Q_stricmp( word, "lastweek" ) ) {
		*days = 7;
		return qtrue;
	}
	if ( !Q_stricmp( word, "lastmonth" ) ) {
		*days = 30;
		return qtrue;
	}
	if ( !Q_stricmp( word, "lastyear" ) ) {
		*days = 365;
		return qtrue;
	}
	if ( !Q_stricmp( word, "last" ) ) {
		*days = 7;
		return qtrue;
	}
	if ( Q_stricmpn( word, "last", 4 ) ) {
		return qfalse;
	}
	if ( word[4] < '0' || word[4] > '9' ) {
		return qfalse;
	}

	end = NULL;
	value = strtol( word + 4, &end, 10 );
	if ( end == word + 4 || *end != '\0' ) {
		return qfalse;
	}
	if ( value < 0 ) {
		value = 0;
	}
	if ( value > RS_CMDLIB_MAX_DAYS ) {
		value = RS_CMDLIB_MAX_DAYS;
	}
	*days = (int)value;
	return qtrue;
}


/* ---- map features ---- */

// modules/mapinfo/mapinfo.c decoded these bits, modules/find/find.c used the
// same names as search words (the Team Arena weapons without the "TA:"
// prefix there).
static const rs_feature_t rs_feature_weapons[] = {
	{ 0x4,    "gaunt",      NULL },
	{ 0x8,    "mg",         NULL },
	{ 0x10,   "sg",         NULL },
	{ 0x20,   "gl",         NULL },
	{ 0x40,   "rl",         NULL },
	{ 0x80,   "lg",         NULL },
	{ 0x100,  "rg",         NULL },
	{ 0x200,  "pg",         NULL },
	{ 0x400,  "bfg",        NULL },
	{ 0x800,  "hook",       NULL },
	{ 0x1000, "chain",      "TA:chain" },
	{ 0x2000, "nail",       "TA:nail" },
	{ 0x4000, "proxlaunch", "TA:proxlaunch" },
	{ 0,      NULL,         NULL }
};

static const rs_feature_t rs_feature_items[] = {
	{ 0x2,      "ra",         NULL },
	{ 0x4,      "ya",         NULL },
	{ 0x8,      "sa",         NULL },
	{ 0x10,     "enviro",     NULL },
	{ 0x20,     "flight",     NULL },
	{ 0x40,     "haste",      NULL },
	{ 0x80,     "health",     NULL },
	{ 0x100,    "largeh",     NULL },
	{ 0x200,    "mega",       NULL },
	{ 0x400,    "smallh",     NULL },
	{ 0x800,    "invis",      NULL },
	{ 0x1000,   "quad",       NULL },
	{ 0x2000,   "regen",      NULL },
	{ 0x4000,   "medkit",     NULL },
	{ 0x8000,   "ptele",      NULL },
	{ 0x10000,  "ammoregen",  NULL },
	{ 0x20000,  "scout",      NULL },
	{ 0x40000,  "doubler",    NULL },
	{ 0x80000,  "guard",      NULL },
	{ 0x100000, "kami",       NULL },
	{ 0x200000, "invu",       NULL },
	{ 0,        NULL,         NULL }
};

static const rs_feature_t rs_feature_funcs[] = {
	{ 0x2,    "door",           NULL },
	{ 0x4,    "button",         NULL },
	{ 0x8,    "teleporter",     NULL },
	{ 0x10,   "jumppad",        NULL },
	{ 0x20,   "movingobject",   NULL },
	{ 0x40,   "shootergrenade", NULL },
	{ 0x80,   "shooterplasma",  NULL },
	{ 0x100,  "shooterrocket",  NULL },
	{ 0x200,  "slick",          NULL },
	{ 0x400,  "water",          NULL },
	{ 0x800,  "fog",            NULL },
	{ 0x1000, "slime",          NULL },
	{ 0x2000, "lava",           NULL },
	{ 0,      NULL,             NULL }
};


const rs_feature_t *RS_FeatureTable( rs_feature_kind_t kind, int *count ) {
	const rs_feature_t	*table;
	int					n = 0;

	switch ( kind ) {
	case RS_FEATURE_WEAPONS:
		table = rs_feature_weapons;
		break;
	case RS_FEATURE_ITEMS:
		table = rs_feature_items;
		break;
	case RS_FEATURE_FUNCS:
	default:
		table = rs_feature_funcs;
		break;
	}

	while ( table[n].bit != 0 ) {
		n++;
	}

	if ( count != NULL ) {
		*count = n;
	}
	return table;
}


const char *RS_FeatureColumn( rs_feature_kind_t kind ) {
	if ( kind == RS_FEATURE_WEAPONS ) {
		return "weapons";
	}
	if ( kind == RS_FEATURE_ITEMS ) {
		return "items";
	}
	return "funcs";
}


static int RS_FeatureAppend( rs_feature_kind_t kind, int bits, qboolean labels, char *buf, int size ) {
	const rs_feature_t	*table;
	int					i;
	int					len = 0;

	if ( buf == NULL || size <= 0 ) {
		return -1;
	}
	buf[0] = '\0';

	for ( table = RS_FeatureTable( kind, NULL ); table->bit != 0; table++ ) {
		const char	*name;
		int			n;

		if ( ( bits & table->bit ) == 0 ) {
			continue;
		}
		name = ( labels && table->label != NULL ) ? table->label : table->name;
		n = (int)strlen( name );
		if ( len + n + 2 > size ) {
			return -1;
		}
		for ( i = 0; i < n; i++ ) {
			buf[len++] = name[i];
		}
		buf[len++] = ' ';
	}

	buf[len] = '\0';
	return len;
}


int RS_FeatureNames( rs_feature_kind_t kind, int bits, char *buf, int size ) {
	return RS_FeatureAppend( kind, bits, qtrue, buf, size );
}


int RS_FeatureWords( rs_feature_kind_t kind, char *buf, int size ) {
	return RS_FeatureAppend( kind, -1, qfalse, buf, size );
}


qboolean RS_FeatureBit( rs_feature_kind_t kind, const char *name, int *bit ) {
	const rs_feature_t	*table;

	if ( name == NULL ) {
		return qfalse;
	}

	for ( table = RS_FeatureTable( kind, NULL ); table->bit != 0; table++ ) {
		if ( !Q_stricmp( table->name, name ) ) {
			if ( bit != NULL ) {
				*bit = table->bit;
			}
			return qtrue;
		}
	}
	return qfalse;
}


qboolean RS_FeatureLookup( const char *name, rs_feature_kind_t *kind, int *bit ) {
	int k;

	for ( k = RS_FEATURE_WEAPONS; k <= RS_FEATURE_FUNCS; k++ ) {
		if ( RS_FeatureBit( (rs_feature_kind_t)k, name, bit ) ) {
			if ( kind != NULL ) {
				*kind = (rs_feature_kind_t)k;
			}
			return qtrue;
		}
	}
	return qfalse;
}


/*
===============
RS_ReplyInit / RS_ReplyPlayer / RS_ReplyAll

Worker side.  Every line is one complete server command, stored with its
recipient so the completion can send it.
===============
*/
void RS_ReplyInit( rs_reply_t *reply, qboolean toAll ) {
	if ( reply == NULL ) {
		return;
	}
	memset( reply, 0, sizeof( *reply ) );
	reply->toAll = toAll;
}


static void RS_ReplyAppend( rs_reply_t *reply, char marker, const char *fmt, va_list argptr ) {
	char	text[RS_REPLY_LINE_LEN];
	int		len;

	if ( reply == NULL || reply->overflow ) {
		return;
	}

	len = Q_vsnprintf( text, sizeof( text ), fmt, argptr );
	if ( len < 0 ) {
		return;
	}
	if ( len >= (int)sizeof( text ) ) {
		// vsnprintf returns the untruncated length
		len = (int)sizeof( text ) - 1;
	}

	if ( reply->len + len + 2 > (int)sizeof( reply->line ) ) {
		reply->overflow = qtrue;
		return;
	}

	reply->line[reply->len++] = marker;
	memcpy( reply->line + reply->len, text, len );
	reply->len += len;
	reply->line[reply->len++] = '\0';
}


void RS_ReplyPlayer( rs_reply_t *reply, const char *fmt, ... ) {
	va_list argptr;

	va_start( argptr, fmt );
	RS_ReplyAppend( reply, reply != NULL && reply->toAll ? RS_REPLY_ALL : RS_REPLY_PLAYER, fmt, argptr );
	va_end( argptr );
}


void RS_ReplyClient( rs_reply_t *reply, const char *fmt, ... ) {
	va_list argptr;

	va_start( argptr, fmt );
	RS_ReplyAppend( reply, RS_REPLY_PLAYER, fmt, argptr );
	va_end( argptr );
}


void RS_ReplyAll( rs_reply_t *reply, const char *fmt, ... ) {
	va_list argptr;

	va_start( argptr, fmt );
	RS_ReplyAppend( reply, RS_REPLY_ALL, fmt, argptr );
	va_end( argptr );
}


/*
===============
RS_ReplySend

Main thread, from the job completion.
===============
*/
void RS_ReplySend( const rs_reply_t *reply, int clientNum ) {
	const char	*text;
	client_t	*cl = NULL;

	if ( reply == NULL ) {
		return;
	}

	if ( svs.clients != NULL && clientNum >= 0 && clientNum < sv.maxclients ) {
		cl = svs.clients + clientNum;
	}

	text = reply->line;
	while ( *text != '\0' ) {
		char marker = *text++;

		if ( marker == RS_REPLY_ALL ) {
			SV_SendServerCommand( NULL, "%s", text );
		} else if ( cl != NULL ) {
			SV_SendServerCommand( cl, "%s", text );
		} else {
			Com_Printf( "%s\n", text );
		}
		text += strlen( text ) + 1;
	}

	if ( reply->overflow ) {
		if ( cl != NULL ) {
			SV_SendServerCommand( cl, "print \"^1-> ^7Output truncated, please narrow the query.^7\n\"" );
		} else {
			Com_Printf( "^1-> ^7Output truncated, please narrow the query.\n" );
		}
	}
}


/*
===============
RS_LinePackInit / RS_LinePackAddV / RS_LinePackFlush

Main thread.  A broadcast board is sent as a few packed "print" commands instead
of one command per line, so neither the 1022 character limit of one command nor
the 64 pending reliable commands of a client can overflow.  The pending text
goes to the recipient it was added for; a flush is required at the end of every
block of output.
===============
*/
void RS_LinePackInit( rs_linepack_t *pack ) {
	if ( pack == NULL ) {
		return;
	}
	pack->to = NULL;
	pack->len = 0;
	pack->text[0] = '\0';
}


void RS_LinePackFlush( rs_linepack_t *pack ) {
	if ( pack == NULL ) {
		return;
	}
	if ( pack->len > 0 ) {
		SV_SendServerCommand( pack->to, "print \"%s\"", pack->text );
	}
	pack->len = 0;
	pack->text[0] = '\0';
}


void RS_LinePackAddV( rs_linepack_t *pack, client_t *to, const char *fmt, va_list argptr ) {
	char	line[RS_LINEPACK_MAX + 1];
	int		len;

	if ( pack == NULL || fmt == NULL ) {
		return;
	}
	if ( pack->len > 0 && pack->to != to ) {
		RS_LinePackFlush( pack );
	}
	pack->to = to;

	len = Q_vsnprintf( line, sizeof( line ), fmt, argptr );
	if ( len < 0 ) {
		return;
	}
	if ( len >= (int)sizeof( line ) ) {
		len = (int)sizeof( line ) - 1;
	}

	if ( pack->len + len > RS_LINEPACK_MAX ) {
		RS_LinePackFlush( pack );
		pack->to = to;
	}
	if ( len > RS_LINEPACK_MAX ) {
		len = RS_LINEPACK_MAX;
	}
	memcpy( pack->text + pack->len, line, len );
	pack->len += len;
	pack->text[pack->len] = '\0';
}


void RS_LinePackAdd( rs_linepack_t *pack, client_t *to, const char *fmt, ... ) {
	va_list	argptr;

	va_start( argptr, fmt );
	RS_LinePackAddV( pack, to, fmt, argptr );
	va_end( argptr );
}


/*
===============
RS_ReplyUserMatches

The "Matched Users" block of modules/time/time.c:191-210.
===============
*/
void RS_ReplyUserMatches( rs_reply_t *reply, const char *name, const rs_userlookup_s *lookup ) {
	char	escaped[RS_VISNAME_LEN];
	char	strip[RS_VISNAME_LEN];
	char	typed[RS_CMDLIB_ARG_LEN];
	int		i;
	int		col;

	RS_ChatEscape( name, typed, sizeof( typed ) );
	RS_ReplyPlayer( reply, RS_USER_MATCHES_LINE1, typed );
	RS_ReplyPlayer( reply, RS_USER_MATCHES_HR );

	for ( i = 0; i < lookup->count; i++ ) {
		const rs_usermatch_t *match = &lookup->match[i];

		RS_ChatEscape( match->visname, escaped, sizeof( escaped ) );
		RS_ChatEscape( match->strip_visname, strip, sizeof( strip ) );

		// legacy widened the column by the colour codes so "%-*s" lines up
		col = RS_USER_MATCHES_COL;
		if ( strlen( escaped ) > strlen( strip ) ) {
			col += (int)( strlen( escaped ) - strlen( strip ) );
		}

		RS_ReplyPlayer( reply, RS_USER_MATCHES_PLACE, i + 1, col, escaped, strip, match->id );
	}

	RS_ReplyPlayer( reply, "print \"\n\"" );
}


/* ---- tie name list of "!rank" ---- */

// one line of eight names, RS_VISNAME_LEN bytes each
#define RS_TIE_LINE_LEN		( RS_CMDLIB_TIE_NAMES * RS_VISNAME_LEN + 32 )


static int RS_AppendText( char *buf, int size, int len, const char *text ) {
	int i = 0;

	while ( text[i] != '\0' && len + 1 < size ) {
		buf[len++] = text[i++];
	}
	buf[len] = '\0';
	return len;
}


/*
===============
RS_ReplyRankTieNames

The name list of modules/rank/rank.c:157-199.  The legacy code appended

  "^7name"        for the first name of the group
  "^2,^7 name^2," for the second one
  "^7name^2, "    for every further one

flushed a line every eight names, and removed the last two bytes of the buffer
it had built before the chat line.  For a group of three or more names that is
the trailing "^2" of the green separator; for a group of two it ate the '^' of
the "^2," and for a group size that is a multiple of eight it wrote two bytes
in front of the buffer.  The last name of the group gets no separator here, so
the list ends with the name and no line is written for an empty rest.
===============
*/
void RS_ReplyRankTieNames( rs_reply_t *reply, const char *const *names, int count, int index, qboolean last ) {
	char	line[RS_TIE_LINE_LEN];
	int		len = 0;
	int		i;

	if ( reply == NULL || names == NULL || count <= 0 ) {
		return;
	}

	line[0] = '\0';

	for ( i = 0; i < count; i++ ) {
		int			position = index + i;
		qboolean	lastname = ( last && i == count - 1 ) ? qtrue : qfalse;
		const char	*prefix;
		const char	*separator;

		// the separator between two names is the prefix of the second one and
		// the suffix of every later one, exactly like the legacy entries
		if ( position == 0 ) {
			prefix = "^7";
			separator = "";
		} else if ( position == 1 ) {
			prefix = "^2,^7 ";
			separator = lastname ? "" : "^2,";
		} else {
			prefix = "^7";
			separator = lastname ? "^2" : "^2, ";
		}

		len = RS_AppendText( line, sizeof( line ), len, prefix );
		len = RS_AppendText( line, sizeof( line ), len, names[i] );
		len = RS_AppendText( line, sizeof( line ), len, separator );
	}

	RS_ReplyPlayer( reply, "print \"\n%s\"", line );
}

#endif // USE_RECORDSYSTEM && DEDICATED
