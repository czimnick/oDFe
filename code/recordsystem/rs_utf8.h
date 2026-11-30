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
// rs_utf8.h -- Latin1 <-> UTF-8 at the boundary of the HTTP backend.  The game
// is Latin1/ASCII, the API speaks UTF-8; only rs_data_http.c and rs_http.c
// convert, never a command.  Pure, no engine dependency.

#ifndef RS_UTF8_H
#define RS_UTF8_H

// Latin1 text for the wire: bytes 0x80..0xFF become the code points of the same
// value, control characters below 0x20 are dropped (they have no business in a
// name or a map).  At most maxChars characters of the input are used (a
// negative value = no limit), the output is cut at a character boundary when
// outSize is too small.  Always terminated, returns the length in bytes.
int RS_Latin1ToUtf8( const char *in, int maxChars, char *out, int outSize );

// Text of the API for the game: characters outside Latin1, malformed sequences
// (truncated, overlong, surrogates, beyond U+10FFFF, stray continuation bytes)
// become '?', control characters below 0x20 are dropped, an over-long text is
// cut at outSize - 1 bytes.  Always terminated, returns the length in bytes.
int RS_Utf8ToLatin1( const char *in, char *out, int outSize );

// the number of characters of a UTF-8 string that fit into maxBytes bytes
// without cutting a sequence (for the schema limits that count characters)
int RS_Utf8Prefix( const char *in, int maxBytes );

#endif // RS_UTF8_H
