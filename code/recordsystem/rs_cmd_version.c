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
// rs_cmd_version.c -- ported "!version" module (modules/version/version.c)
//
// The legacy banner named ioquake3 and the svn revision of the module bundle.
// The modules are compiled in now, so the first line names the engine and the
// second line the version/architecture of the build it runs in.

#include "rs_local.h"
#include "rs_chat.h"

#if defined( USE_RECORDSYSTEM ) && defined( DEDICATED )

#define RS_VERSION_TEXT \
	"chat \"\n" \
	"^1-> ^2oDFe " Q3_VERSION " ^5" PLATFORM_STRING "^7\n" \
	"^1-> ^2recordsystem-modules rev=^5" SVN_VERSION " ^2arch=^5" ARCH_STRING "^7\n" \
	"^1-> ^2programmed by ^1c^2h^3i^4c^5k^6e^7n^2 and ^1<^7hk^1>^7 \""


/*
===============
RS_CmdVersion

No API call involved: the reply is the legacy three line banner, echoed as
"!version" into the chat like the legacy module did.
===============
*/
void RS_CmdVersion( client_t *cl, int firstArg ) {
	int clientNum = RS_ClientNum( cl );

	RS_ChatEchoCommand( cl, firstArg );
	SV_SendServerCommand( NULL, RS_VERSION_TEXT );
	RS_CommandFinished( clientNum );
}

#endif // USE_RECORDSYSTEM && DEDICATED
