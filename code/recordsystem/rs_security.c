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
// rs_security.c -- flood, forbidden commands and maps, blacklist, temp bans
// and the rs_mode watchdog of the legacy rs_security.c, rs_dfcmds.c,
// rs_client.c (ClientConnected) and rs_utils.c (temp ban list)

#include "rs_local.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>

#if defined( USE_RECORDSYSTEM ) && defined( DEDICATED )

// legacy rs_local.h paths.  The blacklist used fopen() relative to the process
// working directory, which for the old start scripts was the directory that
// holds the mod directory, so both files are read and written in
// <fs_homepath>/<fs_game> now; the file names and formats are unchanged.
// forbidden_maps.list is also read from <fs_basepath>/<fs_game> so a file that
// ships next to the server keeps working, as it did through the engine file
// system of the legacy proxy.  Everything is written to the homepath.
#define RS_FORB_MAPS_FILE		"forbidden_maps.list"
#define RS_BLACKLIST_FILE		"rs_blacklist.list"
#define RS_BLACKLIST_LOG_FILE	"rs_blacklist.log"

// RS_ReadFile() reports a file that does not fit into the buffer with this
#define RS_READ_TOO_BIG			(-2)

#define RS_MAX_FORB_MAPS		64		// legacy RS_MAX_FORB_MAPS
#define RS_MAPNAME_LEN			64		// legacy forbiddenMap_t.mapname[64]
#define RS_BLACKLIST_MAX		( 1024 * 64 )	// legacy MAX_RESULT_LENGTH*MAX_ENTRY_LENGTH
#define RS_IP_LEN				64		// legacy ipBanList_t.ip[16], "loopback" and IPv6 need more

typedef struct rs_forbidden_map_s {
	char	mapname[RS_MAPNAME_LEN];
	time_t	timeout;
} rs_forbidden_map_t;

typedef struct rs_ban_s {
	char	ip[RS_IP_LEN];
	time_t	timeout;
} rs_ban_t;

static rs_forbidden_map_t	rs_forbidden_maps[RS_MAX_FORB_MAPS];
static rs_ban_t				rs_bans[MAX_CLIENTS];
static char					rs_blacklist[RS_BLACKLIST_MAX];

// qfalse while the in memory list is not the whole file, so writing it back
// would destroy the rest of it
static qboolean				rs_blacklist_complete = qtrue;

// legacy checkModeChange() remembered the mode in a static
static int					rs_mode_seen = RS_MODE_RUN;


/*
===============
RS_ReadFile

Plain file helpers for the policy files, all main thread only.  Returns the
length of the content in buf, -1 when the file cannot be opened and
RS_READ_TOO_BIG when it does not fit into the buffer (the content in buf is
then incomplete, the caller decides what to do with it).
===============
*/
static int RS_ReadFile( const char *path, char *buf, int size ) {
	FILE	*f;
	int		len;

	buf[0] = '\0';
	f = fopen( path, "rb" );
	if ( f == NULL ) {
		return -1;
	}
	len = (int)fread( buf, 1, size - 1, f );
	buf[len] = '\0';
	if ( fgetc( f ) != EOF ) {
		// there is more in the file than the caller can hold
		fclose( f );
		return RS_READ_TOO_BIG;
	}
	fclose( f );
	return len;
}


// the mod directory does not exist before the engine writes to it for the
// first time, and the record system may write its policy files before that
static qboolean RS_WriteFile( const char *path, const char *text ) {
	FILE	*f;

	FS_CreatePath( path );
	f = fopen( path, "wb" );
	if ( f == NULL ) {
		return qfalse;
	}
	fwrite( text, 1, strlen( text ), f );
	fclose( f );
	return qtrue;
}


static void RS_AppendLog( const char *path, const char *text ) {
	FILE	*f;

	FS_CreatePath( path );
	f = fopen( path, "ab" );
	if ( f == NULL ) {
		return;
	}
	fwrite( text, 1, strlen( text ), f );
	fflush( f );
	fclose( f );
}


/*
===============
RS_ReadPolicyFile

Reads <fs_homepath>/<fs_game>/<qpath>, falling back to <fs_basepath>/<fs_game>/
<qpath>.  path always names the file that was tried last, so the caller can
report it.
===============
*/
static int RS_ReadPolicyFile( const char *qpath, char *buf, int size, char *path, int pathSize ) {
	int len;

	RS_BuildOSPath( path, pathSize, "fs_homepath", qpath );
	len = RS_ReadFile( path, buf, size );
	if ( len != -1 ) {
		return len;
	}

	RS_BuildOSPath( path, pathSize, "fs_basepath", qpath );
	return RS_ReadFile( path, buf, size );
}


static void RS_BlacklistLog( const char *fmt, ... ) {
	char	line[1024];
	char	path[MAX_OSPATH];
	va_list	argptr;
	size_t	used;

	RS_BuildOSPath( path, sizeof( path ), "fs_homepath", RS_BLACKLIST_LOG_FILE );

	used = (size_t)Com_sprintf( line, sizeof( line ), "%s ", RS_TimeISO( time( NULL ) ) );
	va_start( argptr, fmt );
	Q_vsnprintf( line + used, sizeof( line ) - used, fmt, argptr );
	va_end( argptr );
	Q_strcat( line, sizeof( line ), "\n" );

	RS_AppendLog( path, line );
}


// the denied-connect report is rate limited per address: a blocked host would
// otherwise grow rs_blacklist.log at challenge rate
#define RS_BLACKLIST_LOG_SLOTS		8
#define RS_BLACKLIST_LOG_SECONDS	60

typedef struct rs_log_gate_s {
	char	ip[RS_IP_LEN];
	time_t	last;
} rs_log_gate_t;

static rs_log_gate_t	rs_log_gate[RS_BLACKLIST_LOG_SLOTS];


// qtrue when this address may log again, remembers the address otherwise
static qboolean RS_BlacklistLogAllowed( const char *ip ) {
	time_t	now = time( NULL );
	int		i;
	int		oldest = 0;

	for ( i = 0; i < RS_BLACKLIST_LOG_SLOTS; i++ ) {
		if ( !Q_stricmp( rs_log_gate[i].ip, ip ) ) {
			if ( now - rs_log_gate[i].last < RS_BLACKLIST_LOG_SECONDS ) {
				return qfalse;
			}
			rs_log_gate[i].last = now;
			return qtrue;
		}
		if ( rs_log_gate[i].last < rs_log_gate[oldest].last ) {
			oldest = i;
		}
	}

	Q_strncpyz( rs_log_gate[oldest].ip, ip, sizeof( rs_log_gate[oldest].ip ) );
	rs_log_gate[oldest].last = now;
	return qtrue;
}


//=========================================================================
// forbidden maps, legacy rs_dfcmds.c
//=========================================================================

static void RS_LowerString( char *dest, int destSize, const char *src ) {
	int i;

	for ( i = 0; i < destSize - 1 && src[i] != '\0'; i++ ) {
		dest[i] = (char)tolower( (unsigned char)src[i] );
	}
	dest[i] = '\0';
}


/*
===============
RS_ForbiddenMapsValidName

The list is a "name timeout" word list, so a name with a space or with a
character COM_ParseExt() treats specially would break the next import.
===============
*/
static qboolean RS_ForbiddenMapsValidName( const char *mapname ) {
	int i;

	if ( mapname == NULL || mapname[0] == '\0' ) {
		return qfalse;
	}
	for ( i = 0; mapname[i] != '\0'; i++ ) {
		unsigned char c = (unsigned char)mapname[i];

		if ( !isalnum( c ) && c != '_' && c != '-' ) {
			return qfalse;
		}
	}
	// the slot has to hold the name, a truncated one would never match
	return ( i < RS_MAPNAME_LEN ) ? qtrue : qfalse;
}


static void RS_ForbiddenMapsDropSlot( int slot ) {
	int i;

	for ( i = slot; i + 1 < RS_MAX_FORB_MAPS; i++ ) {
		rs_forbidden_maps[i] = rs_forbidden_maps[i + 1];
	}
	memset( &rs_forbidden_maps[RS_MAX_FORB_MAPS - 1], 0, sizeof( rs_forbidden_maps[0] ) );
}


/*
===============
RS_ForbiddenMapTimeout

legacy RS_IsForbiddenMap(): 0 when the map is not listed, the timeout of the
entry otherwise (which may already be in the past).
===============
*/
time_t RS_ForbiddenMapTimeout( const char *mapname ) {
	char	lower[RS_MAPNAME_LEN];
	int		i;

	if ( mapname == NULL ) {
		return 0;
	}
	RS_LowerString( lower, sizeof( lower ), mapname );

	for ( i = 0; i < RS_MAX_FORB_MAPS && rs_forbidden_maps[i].timeout != 0; i++ ) {
		if ( !Q_stricmp( lower, rs_forbidden_maps[i].mapname ) ) {
			return rs_forbidden_maps[i].timeout;
		}
	}
	return 0;
}


static void RS_ForbiddenMapsExport( void ) {
	char	text[BIG_INFO_STRING * 4];
	char	path[MAX_OSPATH];
	int		i;
	size_t	used = 0;

	// legacy wrote the whole zero filled buffer, the file grew to 8 kB
	used = (size_t)Com_sprintf( text, sizeof( text ),
		"/* Do not modify. Changes will be undone unless server is offline. */\n" );

	for ( i = 0; i < RS_MAX_FORB_MAPS && rs_forbidden_maps[i].timeout != 0; i++ ) {
		if ( used + RS_MAPNAME_LEN + 16 > sizeof( text ) ) {
			RS_Printf( "No space left in forbidden maps buffer\n" );
			break;
		}
		used += (size_t)Com_sprintf( text + used, sizeof( text ) - used, "%s %li\n",
			rs_forbidden_maps[i].mapname, (long)rs_forbidden_maps[i].timeout );
	}

	RS_BuildOSPath( path, sizeof( path ), "fs_homepath", RS_FORB_MAPS_FILE );
	if ( !RS_WriteFile( path, text ) ) {
		RS_Printf( "Cannot write %s\n", path );
	}
}


static void RS_ForbiddenMapsImport( void ) {
	char		path[MAX_OSPATH];
	char		text[BIG_INFO_STRING];
	const char	*p;
	int			i = 0;
	int			len;

	memset( rs_forbidden_maps, 0, sizeof( rs_forbidden_maps ) );

	len = RS_ReadPolicyFile( RS_FORB_MAPS_FILE, text, sizeof( text ), path, sizeof( path ) );
	if ( len <= 0 ) {
		// an empty or missing list is not an error, it just forbids nothing
		return;
	}
	if ( len == RS_READ_TOO_BIG ) {
		RS_Printf( "^1%s is bigger than %i characters, the rest is ignored^7\n",
			path, (int)sizeof( text ) - 1 );
	}

	p = text;
	while ( i < RS_MAX_FORB_MAPS ) {
		char		name[RS_MAPNAME_LEN];
		const char	*token;
		time_t		when;

		// the header comment is skipped by COM_ParseExt, and the token it
		// returns lives in one static buffer, so the name is copied out before
		// the next call
		token = COM_ParseExt( &p, qtrue );
		if ( token[0] == '\0' ) {
			break;
		}
		Q_strncpyz( name, token, sizeof( name ) );

		token = COM_ParseExt( &p, qtrue );
		when = ( token[0] != '\0' ) ? (time_t)atol( token ) : 0;

		if ( !RS_ForbiddenMapsValidName( name ) || when == 0 ) {
			// do not let one broken line swallow the rest of the file
			RS_Printf( "^1Skipping the entry of \"%s\" in %s^7\n", name, path );
			continue;
		}

		RS_LowerString( rs_forbidden_maps[i].mapname, sizeof( rs_forbidden_maps[i].mapname ), name );
		rs_forbidden_maps[i].timeout = when;
		i++;
	}

	if ( rs_cvars.debug->integer ) {
		Com_Printf( "Importing %i forbidden maps from \"%s\" (%i characters)\n",
			i, path, len == RS_READ_TOO_BIG ? (int)sizeof( text ) - 1 : len );
	}
}


static void RS_ForbiddenMapsRemoveOutdated( void ) {
	time_t	now = time( NULL );
	int		i;

	for ( i = 0; i < RS_MAX_FORB_MAPS && rs_forbidden_maps[i].timeout != 0; ) {
		if ( rs_forbidden_maps[i].timeout < now ) {
			RS_ForbiddenMapsDropSlot( i );
			continue;
		}
		i++;
	}
}


void RS_ForbiddenMapAdd( const char *mapname, const char *timestring ) {
	char	lower[RS_MAPNAME_LEN];
	time_t	timeout;
	int		i;
	int		slot = -1;

	if ( !RS_ForbiddenMapsValidName( mapname ) ) {
		RS_Printf( "Invalid map name \"%s\": use letters, digits, '_' and '-' only\n", mapname );
		return;
	}
	RS_LowerString( lower, sizeof( lower ), mapname );

	for ( i = 0; i < RS_MAX_FORB_MAPS; i++ ) {
		if ( rs_forbidden_maps[i].timeout == 0 ) {
			slot = i;
			break;
		}
		if ( !Q_stricmp( rs_forbidden_maps[i].mapname, lower ) ) {
			slot = i;
			break;
		}
	}
	if ( slot < 0 ) {
		RS_Printf( "No space left in the forbidden maps list\n" );
		return;
	}

	timeout = RS_IsoToTime( timestring );
	if ( timeout == 0 ) {
		RS_Printf( "Cannot parse the timeout \"%s\"\n", timestring );
		return;
	}

	RS_Printf( "Adding forbidden map \"%s\" with timeout on \"%s\" to slot %i of %i\n",
		lower, RS_TimeISO( timeout ), slot, RS_MAX_FORB_MAPS - 1 );
	Q_strncpyz( rs_forbidden_maps[slot].mapname, lower, sizeof( rs_forbidden_maps[slot].mapname ) );
	rs_forbidden_maps[slot].timeout = timeout;
}


void RS_ForbiddenMapRemove( const char *mapname ) {
	char	lower[RS_MAPNAME_LEN];
	int		i;

	RS_LowerString( lower, sizeof( lower ), mapname );

	for ( i = 0; i < RS_MAX_FORB_MAPS && rs_forbidden_maps[i].timeout != 0; i++ ) {
		if ( !Q_stricmp( rs_forbidden_maps[i].mapname, lower ) ) {
			RS_ForbiddenMapsDropSlot( i );
			RS_Printf( "Removing forbidden map \"%s\" from slot %i of %i\n", lower, i, RS_MAX_FORB_MAPS - 1 );
			return;
		}
	}
	RS_Printf( "Map \"%s\" is not in the list\n", lower );
}


void RS_ForbiddenMapsPrint( void ) {
	int i;

	RS_Printf( "Forbidden Maps\n" );
	RS_Printf( "-------------------\n" );
	RS_Printf( "  <timeout>             <mapname>\n" );
	for ( i = 0; i < RS_MAX_FORB_MAPS && rs_forbidden_maps[i].timeout != 0; i++ ) {
		RS_Printf( "  %s   %s\n", RS_TimeISO( rs_forbidden_maps[i].timeout ), rs_forbidden_maps[i].mapname );
	}
}


void RS_ForbiddenMapsSave( void ) {
	RS_ForbiddenMapsRemoveOutdated();
	RS_ForbiddenMapsExport();
}


//=========================================================================
// blacklist, legacy rs_dfcmds.c
//=========================================================================

/*
===============
RS_BlacklistEntryValid

One address.  ':' is an address character, an IPv6 address has to be
listable; anything else outside of the wildcard and the address characters
would never match a client address, so an entry carrying it is a mistake.
===============
*/
static qboolean RS_BlacklistEntryValid( const char *entry ) {
	int i;

	if ( entry == NULL || entry[0] == '\0' || strlen( entry ) >= RS_IP_LEN ) {
		return qfalse;
	}
	for ( i = 0; entry[i] != '\0'; i++ ) {
		unsigned char c = (unsigned char)entry[i];

		if ( !isalnum( c ) && c != '.' && c != '-' && c != ':' && c != '*' ) {
			return qfalse;
		}
	}
	return qtrue;
}


/*
===============
RS_BlacklistLine

Walks one line: entry is the first word of a live line and empty for a blank
line or a comment line ('#' or '//'), which the legacy tokenizer skipped.  A
commented out address must not be enforced, otherwise it is invisible for the
show and remove commands.  Returns the start of the next line.
===============
*/
static const char *RS_BlacklistLine( const char *line, char *entry, int entrySize ) {
	const char	*end;
	int			len = 0;

	entry[0] = '\0';

	end = strchr( line, '\n' );
	if ( end == NULL ) {
		end = line + strlen( line );
	}
	while ( line < end && isspace( (unsigned char)*line ) ) {
		line++;
	}

	if ( line < end && *line != '#' &&
		!( *line == '/' && line + 1 < end && line[1] == '/' ) ) {
		while ( line < end && !isspace( (unsigned char)*line ) && len < entrySize - 1 ) {
			entry[len++] = *line++;
		}
		entry[len] = '\0';
	}

	return ( *end == '\n' ) ? end + 1 : end;
}


/*
===============
RS_BlacklistCheck

qfalse when the address is blocked.  The legacy matcher, including the two
wildcards: "*" at the start matches the tail of the address, "*" at the end
matches the beginning.
===============
*/
static qboolean RS_BlacklistCheck( const char *entry ) {
	const char	*p = rs_blacklist;
	char		token[RS_IP_LEN];
	int			entryLen;

	if ( entry == NULL || entry[0] == '\0' ) {
		return qtrue;
	}
	entryLen = (int)strlen( entry );

	while ( *p != '\0' ) {
		int tokenLen;

		p = RS_BlacklistLine( p, token, sizeof( token ) );
		tokenLen = (int)strlen( token );
		if ( tokenLen == 0 ) {
			continue;
		}

		if ( token[0] == '*' ) {
			if ( tokenLen - 1 <= entryLen &&
				!strncmp( entry + entryLen - ( tokenLen - 1 ), token + 1, tokenLen - 1 ) ) {
				return qfalse;
			}
		} else if ( token[tokenLen - 1] == '*' ) {
			if ( !strncmp( entry, token, tokenLen - 1 ) ) {
				return qfalse;
			}
		} else if ( entryLen == tokenLen && !strncmp( entry, token, tokenLen ) ) {
			return qfalse;
		}
	}
	return qtrue;
}


static void RS_BlacklistImport( void ) {
	char			path[MAX_OSPATH];
	struct stat		st;
	int				len;

	memset( rs_blacklist, 0, sizeof( rs_blacklist ) );
	rs_blacklist_complete = qtrue;

	RS_BuildOSPath( path, sizeof( path ), "fs_homepath", RS_BLACKLIST_FILE );
	len = RS_ReadFile( path, rs_blacklist, sizeof( rs_blacklist ) );
	if ( len == RS_READ_TOO_BIG ) {
		// the rest of the file is not in memory, so writing this copy back
		// would throw it away; the commands that would write refuse
		rs_blacklist_complete = qfalse;
		RS_Printf( "^1%s is bigger than %i bytes, only the first part is enforced^7\n",
			path, (int)sizeof( rs_blacklist ) - 1 );
		return;
	}
	if ( len >= 0 ) {
		return;
	}

	if ( stat( path, &st ) == 0 ) {
		// the file exists and cannot be read: an empty list lets every blocked
		// address in again, so say it instead of failing silently
		rs_blacklist_complete = qfalse;
		RS_Printf( "^1Cannot read the blacklist %s: no address is blocked^7\n", path );
		return;
	}

	// first run, the legacy created a placeholder so the file exists
	RS_WriteFile( path, "\n" );
	if ( rs_cvars.debug->integer ) {
		Com_Printf( "RecordSystem: created empty blacklist %s\n", path );
	}
}


static void RS_BlacklistExport( void ) {
	char	path[MAX_OSPATH];

	if ( !rs_blacklist_complete ) {
		RS_Printf( "^1Not writing %s: the file could not be read completely^7\n", RS_BLACKLIST_FILE );
		return;
	}

	RS_BuildOSPath( path, sizeof( path ), "fs_homepath", RS_BLACKLIST_FILE );
	if ( !RS_WriteFile( path, rs_blacklist ) ) {
		RS_Printf( "Cannot write %s\n", path );
	}
}


static void RS_BlacklistShow( void ) {
	const char	*p = rs_blacklist;
	char		entry[RS_IP_LEN];
	int			count = 0;

	RS_Printf( "Blacklist Entries \n" );
	RS_Printf( "-------------------\n" );

	while ( *p != '\0' ) {
		p = RS_BlacklistLine( p, entry, sizeof( entry ) );
		if ( entry[0] != '\0' ) {
			count++;
		}
	}
	RS_Printf( "Found %i entries\n", count );

	p = rs_blacklist;
	while ( *p != '\0' ) {
		p = RS_BlacklistLine( p, entry, sizeof( entry ) );
		if ( entry[0] != '\0' ) {
			RS_Printf( "%s \n", entry );
		}
	}
}


static qboolean RS_BlacklistAdd( const char *entry ) {
	size_t used;
	size_t need;

	if ( !RS_BlacklistEntryValid( entry ) ) {
		RS_Printf( "Not an address: \"%s\" (letters, digits and . - : * only)\n", entry );
		return qfalse;
	}
	if ( !RS_BlacklistCheck( entry ) ) {
		RS_Printf( "Already have ip address: %s\n", entry );
		return qfalse;
	}

	used = strlen( rs_blacklist );
	need = strlen( entry ) + 2;
	if ( used + need > sizeof( rs_blacklist ) ) {
		RS_Printf( "Blacklist is full, cannot add: %s\n", entry );
		return qfalse;
	}
	if ( used > 0 && rs_blacklist[used - 1] != '\n' ) {
		Q_strcat( rs_blacklist, sizeof( rs_blacklist ), "\n" );
	}
	Q_strcat( rs_blacklist, sizeof( rs_blacklist ), entry );
	Q_strcat( rs_blacklist, sizeof( rs_blacklist ), "\n" );

	RS_BlacklistLog( "blacklist add %s", entry );
	return qtrue;
}


static qboolean RS_BlacklistRemove( const char *entry ) {
	// 64 kB, too big for the stack of a command handler; comments and the
	// lines that stay are copied over verbatim
	static char	keep[RS_BLACKLIST_MAX];
	const char	*p = rs_blacklist;
	char		line[RS_IP_LEN];
	size_t		len = 0;
	qboolean	found = qfalse;

	if ( entry[0] == '\0' ) {
		return qfalse;
	}

	keep[0] = '\0';
	while ( *p != '\0' ) {
		const char	*next = RS_BlacklistLine( p, line, sizeof( line ) );
		size_t		lineLen = (size_t)( next - p );

		if ( line[0] != '\0' && !Q_stricmp( line, entry ) ) {
			found = qtrue;
		} else if ( len + lineLen < sizeof( keep ) ) {
			memcpy( keep + len, p, lineLen );
			len += lineLen;
			keep[len] = '\0';
		}
		p = next;
	}

	if ( !found ) {
		RS_Printf( "Entry does not exist in blacklist: %s\n", entry );
		return qfalse;
	}

	Q_strncpyz( rs_blacklist, keep, sizeof( rs_blacklist ) );
	RS_BlacklistLog( "blacklist remove %s", entry );
	return qtrue;
}


void RS_BlacklistCheckCommand( const char *entry ) {
	if ( RS_BlacklistCheck( entry ) ) {
		RS_Printf( "^2%s is not listed in the blacklist.\n", entry );
	} else {
		RS_Printf( "^1%s is listed in the blacklist\n", entry );
	}
}


// a blacklist that could not be read completely must not be written back
static qboolean RS_BlacklistWritable( void ) {
	if ( rs_blacklist_complete ) {
		return qtrue;
	}
	RS_Printf( "^1Cannot change the blacklist: %s could not be read completely^7\n",
		RS_BLACKLIST_FILE );
	return qfalse;
}


void RS_BlacklistAddCommand( const char *entry ) {
	if ( !RS_BlacklistWritable() ) {
		RS_BlacklistShow();
		return;
	}
	if ( RS_BlacklistAdd( entry ) ) {
		RS_BlacklistExport();
		RS_BlacklistImport();
	}
	RS_BlacklistShow();
}


void RS_BlacklistRemoveCommand( const char *entry ) {
	if ( !RS_BlacklistWritable() ) {
		RS_BlacklistShow();
		return;
	}
	if ( RS_BlacklistRemove( entry ) ) {
		RS_BlacklistExport();
		RS_BlacklistImport();
	}
	RS_BlacklistShow();
}


void RS_BlacklistShowCommand( void ) {
	RS_BlacklistShow();
}


void RS_BlacklistImportCommand( void ) {
	RS_BlacklistImport();
}


void RS_BlacklistExportCommand( void ) {
	RS_BlacklistExport();
}


//=========================================================================
// temp bans, legacy rs_utils.c tempBanList
//=========================================================================

void RS_TempBansClear( void ) {
	memset( rs_bans, 0, sizeof( rs_bans ) );
}


// 0 when the address is not banned, the remaining seconds otherwise
time_t RS_TempBanCheck( const char *ip ) {
	time_t	now = time( NULL );
	int		i;

	for ( i = 0; i < MAX_CLIENTS; i++ ) {
		if ( rs_bans[i].timeout == 0 ) {
			continue;
		}
		if ( rs_bans[i].timeout < now ) {
			// expired entry
			rs_bans[i].timeout = 0;
			rs_bans[i].ip[0] = '\0';
			continue;
		}
		if ( !strcmp( rs_bans[i].ip, ip ) ) {
			return rs_bans[i].timeout - now;
		}
	}
	return 0;
}


void RS_TempBanAdd( const char *ip, time_t seconds ) {
	int i;

	if ( ip == NULL || ip[0] == '\0' ) {
		return;
	}

	// refresh an existing entry instead of adding a second one
	for ( i = 0; i < MAX_CLIENTS; i++ ) {
		if ( rs_bans[i].timeout != 0 && !strcmp( rs_bans[i].ip, ip ) ) {
			rs_bans[i].timeout = time( NULL ) + seconds;
			return;
		}
	}
	for ( i = 0; i < MAX_CLIENTS; i++ ) {
		if ( rs_bans[i].timeout == 0 ) {
			Q_strncpyz( rs_bans[i].ip, ip, sizeof( rs_bans[i].ip ) );
			rs_bans[i].timeout = time( NULL ) + seconds;
			return;
		}
	}
	RS_Printf( "Temp ban list is full, cannot ban %s\n", ip );
}


void RS_TempBansPrint( void ) {
	time_t	now = time( NULL );
	int		i;
	int		printed = 0;

	RS_Printf( S_COLOR_YELLOW "Temp. Bans\n" );
	RS_Printf( S_COLOR_YELLOW "==========\n" );

	for ( i = 0; i < MAX_CLIENTS; i++ ) {
		if ( rs_bans[i].timeout == 0 ) {
			continue;
		}
		if ( rs_bans[i].timeout < now ) {
			rs_bans[i].timeout = 0;
			rs_bans[i].ip[0] = '\0';
			continue;
		}
		RS_Printf( S_COLOR_YELLOW "ip: %s(%u) until %s\n", rs_bans[i].ip,
			(unsigned int)rs_bans[i].timeout, RS_TimeISO( rs_bans[i].timeout ) );
		printed++;
	}

	if ( printed == 0 ) {
		RS_Printf( S_COLOR_YELLOW "empty\n" );
	}
}


//=========================================================================
// client command policy, legacy rs_security.c
//=========================================================================

// commands that are swallowed: the voice variants let a player spam sounds
// the server cannot rate limit, see the legacy RS_IsForbiddenCMD()
static const char *const rs_forbidden_cmds[] = {
	"vsay", "vosay",
	"vtell", "votell",
	"vteam", "voteam",
	"vtaunt", "votaunt",
	"vsay_team", "vosay_team"
};

// commands that take part in the flood limit, see legacy RS_IsFloodCmd()
static const char *const rs_flood_cmds[] = {
	"say",
	"tell",
	"team",
	"taunt",
	"say_team"
};


// the lists hold command prefixes: "say" also covers "say_team"
static qboolean RS_MatchesCmdList( const char *cmd, const char *const *list, int count ) {
	int i;

	for ( i = 0; i < count; i++ ) {
		if ( !Q_stricmpn( cmd, list[i], (int)strlen( list[i] ) ) ) {
			return qtrue;
		}
	}
	return qfalse;
}


/*
===============
RS_SecurityFlood

legacy RS_IsFlooding(): the commands of rs_flood_cmds are counted per second,
a player above rs_floodlimit is muted, writing while muted adds a penalty and
rs_floodMaxMuteTime caps the mute.  rs_floodKickFactor turns repeated flooding
into a kick.
===============
*/
qboolean RS_SecurityFlood( client_t *cl ) {
	rs_client_t	*rscl;
	const char	*cmd;
	int			limit;
	int			maxMute;
	int			kickFactor;
	int			now;

	if ( rs_cvars.floodlimit == NULL || !rs_cvars.floodlimit->integer ) {
		return qfalse;
	}

	rscl = RS_Client( RS_ClientNum( cl ) );
	if ( rscl == NULL ) {
		return qfalse;
	}

	cmd = Cmd_Argv( 0 );
	if ( cmd[0] == '\0' ) {
		return qfalse;
	}
	if ( !RS_MatchesCmdList( cmd, rs_flood_cmds, ARRAY_LEN( rs_flood_cmds ) ) ) {
		return qfalse;
	}

	limit = rs_cvars.floodlimit->integer;
	maxMute = rs_cvars.flood_max_mute_time->integer;
	kickFactor = rs_cvars.flood_kick_factor->integer;
	now = (int)time( NULL );

	if ( rscl->floodprogress < now ) {
		rscl->floodprogress = now;
	}
	rscl->floodprogress++;

	if ( kickFactor && ( rscl->floodprogress - now ) > ( limit * kickFactor ) ) {
		SV_DropClient( cl, "^7was kicked due to flooding." );
		RS_Printf( "[%i] was kicked due to flooding.\n", RS_ClientNum( cl ) );
		return qtrue;
	}

	if ( ( rscl->floodprogress - now ) > limit ) {
		// writing while muted is punished
		rscl->floodprogress += 5;

		if ( maxMute && ( rscl->floodprogress - now ) > maxMute ) {
			rscl->floodprogress = now + maxMute;
		}

		SV_SendServerCommand( cl, "print \"^1YOU HAVE BEEN MUTED FOR %i SECONDS^7\n\"",
			rscl->floodprogress - now - limit );
		return qtrue;
	}

	return qfalse;
}


/*
===============
RS_SecurityForbiddenCommand

legacy RS_IsForbiddenDFCommand(): the voice commands and, with rs_noFiremissile,
the defrag firemissile command.
===============
*/
qboolean RS_SecurityForbiddenCommand( client_t *cl ) {
	const char	*cmd;
	rs_client_t	*rscl;
	char		lower[64];

	cmd = Cmd_Argv( 0 );
	if ( cmd[0] == '\0' ) {
		return qfalse;
	}

	RS_LowerString( lower, sizeof( lower ), cmd );

	if ( rs_cvars.no_firemissile->integer && !strncmp( lower, "firemissile", 11 ) ) {
		SV_SendServerCommand( cl, "chat \"%s '^3%s^7' ^1has been deactivated.^7\"", RS_PRINT_PREFIX, cmd );
		return qtrue;
	}

	if ( !RS_MatchesCmdList( lower, rs_forbidden_cmds, ARRAY_LEN( rs_forbidden_cmds ) ) ) {
		return qfalse;
	}

	rscl = RS_Client( RS_ClientNum( cl ) );
	SV_SendServerCommand( cl, "chat \"%s '^3%s^7' ^1has been deactivated.^7\"", RS_PRINT_PREFIX, cmd );
	if ( rscl != NULL ) {
		// the full userinfo holds the private slot password
		RS_Printf( "^1FORBIDDEN COMMAND:^7 %s^7 (%s) used \"%s\"\n", rscl->name, rscl->ip, cmd );
	}
	return qtrue;
}


/*
===============
RS_SecurityCallvoteForbiddenMap

legacy RS_IsCallvoteForbiddenMap(): a vote for a map that is on the forbidden
list is swallowed and the player is told until when the map is excluded.
===============
*/
qboolean RS_SecurityCallvoteForbiddenMap( client_t *cl ) {
	char		param2[RS_MAPNAME_LEN];
	const char	*mapname;
	rs_client_t	*rscl;
	time_t		timeout;

	if ( Cmd_Argc() <= 2 ) {
		return qfalse;
	}
	if ( Q_stricmp( Cmd_Argv( 0 ), "callvote" ) && Q_stricmp( Cmd_Argv( 0 ), "cv" ) ) {
		return qfalse;
	}
	if ( Q_stricmp( Cmd_Argv( 1 ), "map" ) ) {
		return qfalse;
	}

	mapname = Cmd_Argv( 2 );
	RS_LowerString( param2, sizeof( param2 ), mapname );

	timeout = RS_ForbiddenMapTimeout( param2 );
	if ( timeout <= time( NULL ) ) {
		return qfalse;
	}

	rscl = RS_Client( RS_ClientNum( cl ) );
	RS_Printf( "%s^7 tried to callvote a forbidden map (\"%s^7\")\n",
		rscl != NULL ? rscl->name : cl->name, param2 );
	SV_SendServerCommand( cl, "chat \"%s '^3%s^7' ^1has been excluded until ^3%s^1.^7\"",
		RS_PRINT_PREFIX, param2, RS_TimeISO( timeout ) );
	return qtrue;
}


//=========================================================================
// connection policy, legacy rs_client.c ClientConnected
//=========================================================================

/*
===============
RS_SecurityConnect

Called from RS_ClientConnect after the slot was refreshed: rs_noNewConnect,
temp bans, the per address connection limit and the blacklist, in the legacy
order.  A returned string is the reason sent to the client.
===============
*/
const char *RS_SecurityConnect( client_t *cl ) {
	int			clientNum = RS_ClientNum( cl );
	rs_client_t	*rscl;
	time_t		remaining;
	int			maxConnections;
	int			found;
	int			i;

	if ( clientNum < 0 ) {
		return NULL;
	}
	rscl = RS_Client( clientNum );
	if ( rscl == NULL ) {
		return NULL;
	}

	if ( rs_cvars.no_new_connect->integer ) {
		return "Sorry, server is latched for shutdown.";
	}

	remaining = RS_TempBanCheck( rscl->ip );
	if ( remaining ) {
		RS_Printf( "player \"%s\"(%s) is temp banned for another %s\n",
			rscl->name, rscl->ip, RS_DelayToString( remaining ) );
		return va( "You are banned for another %s", RS_DelayToString( remaining ) );
	}

	maxConnections = rs_cvars.max_client_connections->integer;
	if ( maxConnections != 0 ) {
		found = 0;
		// svs.clients holds sv.maxclients slots, it is not MAX_CLIENTS long
		for ( i = 0; i < sv.maxclients; i++ ) {
			if ( i == clientNum || svs.clients[i].state == CS_FREE ) {
				continue;
			}
			if ( strcmp( rscl->ip, rs_clients[i].ip ) ) {
				continue;
			}
			found++;
			if ( maxConnections < found + 1 ) {
				RS_Printf( "%s^7 has too many connections. Dropped.\n", rscl->name );
				return "Too many connections for this IP-Address";
			}
		}
	}

	if ( !RS_BlacklistCheck( rscl->ip ) ) {
		// a blocked host can retry as fast as it can send challenges, so the
		// console line and the log entry are throttled per address
		if ( RS_BlacklistLogAllowed( rscl->ip ) ) {
			RS_Printf( "^1%s^7 is listed in the block list (%s). Dropped.\n", rscl->name, rscl->ip );
			RS_BlacklistLog( "connection denied: %s (%s) is listed in the block list",
				rscl->name, rscl->ip );
		}
		return "IP-Address is listed in the block list";
	}

	return NULL;
}


/*
===============
RS_SecurityModeWatchdog

legacy checkModeChange(): a changed rs_mode restarts the map, so an admin
cannot switch the record mode in the middle of a run.
===============
*/
void RS_SecurityModeWatchdog( void ) {
	int mode;

	if ( rs_cvars.mode == NULL ) {
		return;
	}
	mode = rs_cvars.mode->integer;
	if ( mode == rs_mode_seen ) {
		return;
	}

	// legacy initialized the remembered mode to RS_MODE_RUN when the game
	// started, so a config that sets rs_mode restarted the map once at boot;
	// rs_mode_seen starts with the value the map was started with now
	rs_mode_seen = mode;
	SV_SendServerCommand( NULL, "chat \"^1RECORD SYSTEM MODE CHANGED! RESTARTING SERVER!^7\"" );
	Cbuf_AddText( "map_restart 0.001\n" );
}


void RS_SecurityMapStart( void ) {
	if ( rs_cvars.mode != NULL ) {
		rs_mode_seen = rs_cvars.mode->integer;
	}
}


/*
===============
RS_SecurityInit / RS_SecurityShutdown
===============
*/
void RS_SecurityInit( void ) {
	RS_TempBansClear();
	RS_ForbiddenMapsImport();
	RS_ForbiddenMapsRemoveOutdated();
	RS_BlacklistImport();
	RS_SecurityMapStart();
}


void RS_SecurityShutdown( void ) {
	// the end of the session, i.e. a stopped server or a new game module; a map
	// change does not come through here, so a temp ban survives it.  The legacy
	// cleared the list on every map change, which let a banned player back in
	// after one vote.
	RS_TempBansClear();
}

#endif // USE_RECORDSYSTEM && DEDICATED
