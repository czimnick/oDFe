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
// rs_cmd_help.c -- ported "!help" command (rs_modules.c M_CMD_help)
//
// The legacy proxy registered "!help" itself and printed the ModuleInfo of
// every loaded module.  The command table in rs_chat.c carries those strings
// now.
//
// Deviations: a command that the proxy registered twice ("login" and "!login")
// is listed once, as "!login"; the first line of the detail block showed the
// proxy's version/svn revision, here it is the engine build.

#include "rs_local.h"
#include "rs_chat.h"

#if defined( USE_RECORDSYSTEM ) && defined( DEDICATED )


static const char *RS_HelpName( const rs_cmd_t *entry, char *buf, int size ) {
	Com_sprintf( buf, size, "!%s", entry->name );
	return buf;
}


static void RS_HelpDetail( client_t *cl, qboolean toAll, const rs_cmd_t *entry ) {
	char		name[64];

	RS_HelpName( entry, name, sizeof( name ) );

	SV_SendServerCommand( toAll ? NULL : cl, "print \"version %s %s\n\"", Q3_VERSION, PLATFORM_STRING );
	SV_SendServerCommand( toAll ? NULL : cl,
		"print \"\n %s ^1(^7Author: %s^1)^7\n^5----------------------------------^7\n\"", name, entry->author );
	SV_SendServerCommand( toAll ? NULL : cl, "print \"^1Description:^7\n %s^7\n\n\"", entry->description );
	SV_SendServerCommand( toAll ? NULL : cl, "print \"^1usage:^7\n %s^7\n\n\"", entry->usage );
}


static void RS_HelpList( client_t *cl, qboolean toAll ) {
	const rs_cmd_t	*table;
	char			name[64];
	int				count;
	int				i;

	table = RS_CmdTable( &count );

	SV_SendServerCommand( toAll ? NULL : cl, "print \"^7\nInformation about commands...\n^5----------------------------------^7\n\"" );
	for ( i = 0; i < count; i++ ) {
		SV_SendServerCommand( toAll ? NULL : cl, "print \" %-10s ^5-> ^1(^7Author: %s^1)^7\n\"",
			RS_HelpName( &table[i], name, sizeof( name ) ), table[i].author );
	}
}


/*
===============
RS_CmdHelp

Legacy argument handling: every "show" word broadcasts the reply, the first
other word is the command to explain; without one the command list is printed.
An unknown command prints nothing, as in the legacy proxy.
===============
*/
void RS_CmdHelp( client_t *cl, int firstArg ) {
	const char	*wanted = NULL;
	const char	*word;
	int			clientNum = RS_ClientNum( cl );
	qboolean	toAll = qfalse;
	int			i;

	for ( i = firstArg; i < Cmd_Argc(); i++ ) {
		word = Cmd_Argv( i );
		if ( !Q_stricmp( word, "show" ) ) {
			toAll = qtrue;
		} else if ( wanted == NULL ) {
			wanted = word;
		}
	}

	if ( wanted != NULL ) {
		const rs_cmd_t *entry = RS_CmdFind( wanted );

		if ( entry != NULL ) {
			RS_HelpDetail( cl, toAll, entry );
		}
	} else {
		RS_HelpList( cl, toAll );
	}

	RS_CommandFinished( clientNum );
}

#endif // USE_RECORDSYSTEM && DEDICATED
