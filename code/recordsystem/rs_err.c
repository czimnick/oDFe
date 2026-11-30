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
// rs_err.c -- the error helpers of rs_data.h that every backend and the unit
// tests use

#include "rs_local.h"
#include "rs_data.h"

#if defined( USE_RECORDSYSTEM ) && defined( DEDICATED )

void RS_ErrClear( rs_err_t *err ) {
	if ( err != NULL ) {
		err->code = RS_ERR_NONE;
		err->text[0] = '\0';
		err->limited = qfalse;
	}
}


void RS_ErrSet( rs_err_t *err, rs_errcode_t code, const char *text ) {
	if ( err != NULL ) {
		err->code = code;
		Q_strncpyz( err->text, text != NULL ? text : "", sizeof( err->text ) );
		err->limited = qfalse;
	}
}

#endif // USE_RECORDSYSTEM && DEDICATED
