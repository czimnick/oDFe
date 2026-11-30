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
// rs_cmd_me.c -- ported "me" module (modules/me/me.c)

#include "rs_local.h"
#include "rs_chat.h"
#include "rs_cmdlib.h"

#if defined( USE_RECORDSYSTEM ) && defined( DEDICATED )

#define RS_ME_MAX_TEXT	100		// legacy MAX_TEXT_LEN
// strlen("chat \"^1->^7^5^7\"") of the legacy length check
#define RS_ME_OVERHEAD	17
#define RS_ME_TOO_LONG	"print \"The message is too long.\""


/*
===============
RS_CmdMe

"chat \"^1->^7 <name>^5<text>^7\"" to every player, from the arguments after
the command word.  The legacy code pasted the raw words, a quote in the text
ended the chat command and the rest of the line ran as server commands; the
shared chat escape replaces it.
===============
*/
void RS_CmdMe( client_t *cl, int firstArg ) {
	char	text[RS_ME_MAX_TEXT + 1];
	char	word[RS_CMDLIB_ARG_LEN];
	char	name[MAX_NAME_LENGTH];
	int		clientNum = RS_ClientNum( cl );
	int		argc = Cmd_Argc();
	int		used = 0;
	int		i;

	for ( i = firstArg; i < argc; i++ ) {
		int len;

		RS_ChatEscape( Cmd_Argv( i ), word, sizeof( word ) );
		len = (int)strlen( word );

		// legacy: overhead + name + word + text < MAX_TEXT_LEN
		if ( RS_ME_OVERHEAD + (int)strlen( cl->name ) + len + used >= RS_ME_MAX_TEXT ) {
			SV_SendServerCommand( cl, RS_ME_TOO_LONG );
			RS_CommandFinished( clientNum );
			return;
		}

		text[used++] = ' ';
		memcpy( text + used, word, len );
		used += len;
	}
	text[used] = '\0';

	RS_ChatEscape( cl->name, name, sizeof( name ) );
	SV_SendServerCommand( NULL, "chat \"^1->^7 %s^5%s^7\"", name, text );
	RS_CommandFinished( clientNum );
}

#endif // USE_RECORDSYSTEM && DEDICATED
