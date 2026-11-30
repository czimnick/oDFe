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
// rs_login.c -- pure helpers of the in-game device login

#include "rs_login.h"

#if defined( USE_RECORDSYSTEM ) && defined( DEDICATED )

// every byte below this bound maps uniformly onto the alphabet, above it the
// value would make the first characters more likely
#define RS_LOGIN_RANDOM_LIMIT	( 256 - ( 256 % RS_LOGIN_ALPHABET_LEN ) )


qboolean RS_LoginCodeFromBytes( const byte *bytes, int count, char *out, int size, int *used ) {
	int n = 0;
	int i = 0;

	if ( out == NULL || size < RS_LOGIN_CODE_LEN + 1 || used == NULL ) {
		return qfalse;
	}
	*used = 0;

	while ( n < RS_LOGIN_CODE_LEN ) {
		int value;

		if ( bytes == NULL || i >= count ) {
			out[n] = '\0';
			*used = i;
			return qfalse;
		}
		value = bytes[i++];
		if ( value >= RS_LOGIN_RANDOM_LIMIT ) {
			continue;
		}
		out[n++] = RS_LOGIN_ALPHABET[value % RS_LOGIN_ALPHABET_LEN];
	}

	out[n] = '\0';
	*used = i;
	return qtrue;
}


static char RS_LoginUpper( char c ) {
	return ( c >= 'a' && c <= 'z' ) ? (char)( c - 'a' + 'A' ) : c;
}


qboolean RS_LoginCodeNormalize( const char *in, char *out, int size ) {
	int n = 0;

	if ( in == NULL || out == NULL || size < RS_LOGIN_CODE_LEN + 1 ) {
		return qfalse;
	}

	while ( *in != '\0' ) {
		char c = RS_LoginUpper( *in++ );

		if ( c == ' ' || c == '\t' || c == '-' ) {
			continue;
		}
		if ( c == '\0' || strchr( RS_LOGIN_ALPHABET, c ) == NULL || n >= RS_LOGIN_CODE_LEN ) {
			out[0] = '\0';
			return qfalse;
		}
		out[n++] = c;
	}

	out[n] = '\0';
	return ( n == RS_LOGIN_CODE_LEN ) ? qtrue : qfalse;
}


void RS_LoginCodeDisplay( const char *code, char *out, int size ) {
	char canonical[RS_LOGIN_CODE_LEN + 1];

	if ( out == NULL || size < 1 ) {
		return;
	}
	out[0] = '\0';
	if ( size < RS_LOGIN_CODE_LEN + 2 ) {
		return;
	}
	if ( !RS_LoginCodeNormalize( code, canonical, sizeof( canonical ) ) ) {
		return;
	}

	Com_sprintf( out, size, "%.4s-%.4s", canonical, canonical + 4 );
}


void RS_LoginPlayerName( const char *in, char *out, int size ) {
	int len = 0;

	if ( out == NULL || size < 1 ) {
		return;
	}
	out[0] = '\0';
	if ( in == NULL ) {
		return;
	}

	while ( *in != '\0' && len < RS_LOGIN_PLAYER_NAME_LEN && len < size - 1 ) {
		unsigned char c;

		if ( *in == '^' ) {
			// colour code: a caret and the character after it, broken or not
			in++;
			if ( *in != '\0' ) {
				in++;
			}
			continue;
		}
		c = (unsigned char)*in++;
		// the confirm page only needs readable text; the legacy names are
		// latin1, so anything above ASCII would need a conversion there
		if ( c < 0x20 || c > 0x7e ) {
			continue;
		}
		out[len++] = (char)c;
	}
	out[len] = '\0';
}


// accepted starts of the ring that are less than window seconds old
static int RS_LoginStartsInWindow( const int *starts, int count, int now, int window ) {
	int recent = 0;
	int i;

	for ( i = 0; i < count; i++ ) {
		int age;

		if ( starts[i] == 0 ) {
			continue;
		}
		age = now - starts[i];
		// a clock that jumped back makes an entry unusable, not a block
		if ( age < 0 || age >= window ) {
			continue;
		}
		recent++;
	}
	return recent;
}


// qtrue when one of the accepted starts is younger than the interval
static qboolean RS_LoginStartTooSoon( const int *starts, int count, int now ) {
	int i;

	for ( i = 0; i < count; i++ ) {
		int age;

		if ( starts[i] == 0 ) {
			continue;
		}
		age = now - starts[i];
		if ( age >= 0 && age < RS_LOGIN_START_INTERVAL ) {
			return qtrue;
		}
	}
	return qfalse;
}


// the entry of an ip, a free one or the least recently used one
static rs_login_ip_limit_t *RS_LoginIpEntry( rs_login_limits_t *limits, const char *ip ) {
	rs_login_ip_limit_t	*free_entry = NULL;
	rs_login_ip_limit_t	*oldest = NULL;
	int					i;

	for ( i = 0; i < RS_LOGIN_IP_MAX; i++ ) {
		rs_login_ip_limit_t *entry = &limits->ip[i];

		if ( entry->ip[0] == '\0' ) {
			if ( free_entry == NULL ) {
				free_entry = entry;
			}
			continue;
		}
		if ( strcmp( entry->ip, ip ) == 0 ) {
			return entry;
		}
		if ( oldest == NULL || entry->seen < oldest->seen ) {
			oldest = entry;
		}
	}

	// RS_LOGIN_IP_MAX > 0, so one of the two exists
	free_entry = ( free_entry != NULL ) ? free_entry : oldest;
	memset( free_entry, 0, sizeof( *free_entry ) );
	Q_strncpyz( free_entry->ip, ip, sizeof( free_entry->ip ) );
	return free_entry;
}


rs_login_limit_result_t RS_LoginLimitTry( rs_login_limits_t *limits, const char *ip, int now ) {
	rs_login_ip_limit_t	*entry;
	int					recent;

	if ( limits == NULL || ip == NULL || ip[0] == '\0' ) {
		// the address comes from the connection and a connected slot always has
		// one; without it there is no history to check, so the start is allowed
		return RS_LOGIN_START_ALLOWED;
	}

	// the whole server first: a burst over many addresses is refused here
	recent = RS_LoginStartsInWindow( limits->server_starts, RS_LOGIN_SERVER_START_MAX,
		now, RS_LOGIN_SERVER_START_WINDOW );
	if ( recent >= RS_LOGIN_SERVER_START_MAX ) {
		return RS_LOGIN_START_SERVER_LIMIT;
	}

	entry = RS_LoginIpEntry( limits, ip );

	// the used up window first: "too many" is the real reason then, a start
	// inside the 5 s interval of an exhausted ip would only be told "too fast"
	recent = RS_LoginStartsInWindow( entry->starts, RS_LOGIN_START_MAX, now, RS_LOGIN_START_WINDOW );
	if ( recent >= RS_LOGIN_START_MAX ) {
		return RS_LOGIN_START_TOO_MANY;
	}
	if ( RS_LoginStartTooSoon( entry->starts, RS_LOGIN_START_MAX, now ) ) {
		return RS_LOGIN_START_TOO_SOON;
	}

	entry->starts[entry->next] = now;
	entry->next = ( entry->next + 1 ) % RS_LOGIN_START_MAX;
	entry->seen = now;
	limits->server_starts[limits->server_next] = now;
	limits->server_next = ( limits->server_next + 1 ) % RS_LOGIN_SERVER_START_MAX;
	return RS_LOGIN_START_ALLOWED;
}


qboolean RS_LoginCleanupDue( int last, int now ) {
	if ( last <= 0 ) {
		return qtrue;
	}
	if ( now < last ) {
		// a clock that jumped back must not stop the cleanup for ever
		return qtrue;
	}
	return ( now - last >= RS_LOGIN_CLEANUP_INTERVAL ) ? qtrue : qfalse;
}

#endif // USE_RECORDSYSTEM && DEDICATED
