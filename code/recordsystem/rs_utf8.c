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
// rs_utf8.c -- see rs_utf8.h

#include "rs_utf8.h"

#include <stddef.h>

int RS_Latin1ToUtf8( const char *in, int maxChars, char *out, int outSize ) {
	int len = 0;
	int chars = 0;

	if ( outSize <= 0 ) {
		return 0;
	}
	while ( *in != '\0' && ( maxChars < 0 || chars < maxChars ) ) {
		unsigned char c = (unsigned char)*in++;

		if ( c < 0x20 ) {
			continue;
		}
		if ( c < 0x80 ) {
			if ( len + 1 >= outSize ) {
				break;
			}
			out[len++] = (char)c;
		} else {
			if ( len + 2 >= outSize ) {
				break;
			}
			out[len++] = (char)( 0xC0 | ( c >> 6 ) );
			out[len++] = (char)( 0x80 | ( c & 0x3F ) );
		}
		chars++;
	}
	out[len] = '\0';
	return len;
}


// length of the well formed UTF-8 sequence at in (1..4), 0 when it is malformed;
// *cp is its code point
static int RS_Utf8Decode( const unsigned char *in, unsigned int *cp ) {
	unsigned int c = in[0];

	if ( c < 0x80 ) {
		*cp = c;
		return 1;
	}
	if ( c >= 0xC2 && c <= 0xDF ) {
		if ( ( in[1] & 0xC0 ) != 0x80 ) {
			return 0;
		}
		*cp = ( ( c & 0x1F ) << 6 ) | ( in[1] & 0x3F );
		return 2;
	}
	if ( c >= 0xE0 && c <= 0xEF ) {
		if ( ( in[1] & 0xC0 ) != 0x80 || ( in[2] & 0xC0 ) != 0x80 ) {
			return 0;
		}
		*cp = ( ( c & 0x0F ) << 12 ) | ( ( in[1] & 0x3F ) << 6 ) | ( in[2] & 0x3F );
		if ( *cp < 0x800 || ( *cp >= 0xD800 && *cp <= 0xDFFF ) ) {
			return 0;	// overlong, surrogate
		}
		return 3;
	}
	if ( c >= 0xF0 && c <= 0xF4 ) {
		if ( ( in[1] & 0xC0 ) != 0x80 || ( in[2] & 0xC0 ) != 0x80 || ( in[3] & 0xC0 ) != 0x80 ) {
			return 0;
		}
		*cp = ( ( c & 0x07 ) << 18 ) | ( ( in[1] & 0x3F ) << 12 ) | ( ( in[2] & 0x3F ) << 6 ) | ( in[3] & 0x3F );
		if ( *cp < 0x10000 || *cp > 0x10FFFF ) {
			return 0;
		}
		return 4;
	}
	return 0;
}


int RS_Utf8ToLatin1( const char *in, char *out, int outSize ) {
	const unsigned char	*p = (const unsigned char *)in;
	int					len = 0;

	if ( outSize <= 0 ) {
		return 0;
	}
	while ( *p != '\0' && len < outSize - 1 ) {
		unsigned int	cp = 0;
		int				used = RS_Utf8Decode( p, &cp );

		if ( used == 0 ) {
			// a malformed sequence: one '?', skip the lead byte; the
			// continuation bytes that follow become '?' as well
			out[len++] = '?';
			p++;
			continue;
		}
		p += used;
		if ( cp < 0x20 ) {
			continue;
		}
		out[len++] = ( cp <= 0xFF ) ? (char)cp : '?';
	}
	out[len] = '\0';
	return len;
}


int RS_Utf8Prefix( const char *in, int maxBytes ) {
	const unsigned char	*p = (const unsigned char *)in;
	int					len = 0;

	while ( p[len] != '\0' ) {
		unsigned int	cp;
		int				used = RS_Utf8Decode( p + len, &cp );

		if ( used == 0 ) {
			used = 1;
		}
		if ( len + used > maxBytes ) {
			break;
		}
		len += used;
	}
	return len;
}
