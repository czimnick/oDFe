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
// rs_cmd_challenge.c -- ported "!challenge" module (modules/challenge/challenge.c)
//
// A timed team challenge: the players that joined are split into a red and a
// blue team by their position in the list, every player contributes the defrag
// time of his last finished run, and the team with the lower average time wins
// when the timer runs out.
//
// The legacy module ran the timer in a worker thread that slept 60 s per
// minute (`RS_JobsEnqueueVoid( rs_challenge_run )`) and copied whole
// rs_client structs (pointers to the playerstate, the userinfo and the argv
// included) into a module level array.  The port is a state machine that is
// ticked from RS_Frame on the main thread: no thread, no sleeping, and a slot
// is identified by its client number plus the record system generation it had
// when it joined.
//
// Deviations from the legacy module:
//  * no worker thread and no sleep: RS_ChallengeFrame() counts the minutes from
//    Sys_Milliseconds(), the messages of the legacy loop are sent from there
//  * a player that disconnects (or whose slot is reused) leaves the challenge,
//    the player count and the board follow.  The legacy array kept the dangling
//    copy and ChallengePrintBoard() dereferenced GetPlayerByNum() without a
//    NULL check
//  * the defrag time of a player is the timer value of his last finished run,
//    read from the defrag timer stats of the playerstate on the stop edge
//    (rs_demo.c reads the same fields).  The legacy read the mstime the demo
//    recorder happened to copy into the proxy client, so a player without a
//    demo recording never had a time
//  * a map change and a shutdown cancel a running challenge silently (the
//    legacy kept the timer over the map change while the copied clients went
//    stale) and clear the player list
//  * "!challenge start" with fewer than two players answers the legacy text and
//    leaves the module idle; the legacy had already set in_progress before it
//    looked at the enqueue result
//  * the usage text closes its print command and lists the sub-commands the
//    module accepted but its help did not mention (the legacy line ended in a
//    "\n" without the closing quote)
//  * the minutes argument is a whole number 1..119 (the legacy atoi() read
//    "10x" as 10); an invalid word is ignored like the legacy did
//  * player names are escaped for the print command
//  * the board, the results and the "add all" join lines are packed into print
//    commands of up to 900 bytes: one command per player overflowed the 64
//    pending reliable commands of a client and dropped every participant
//  * the module itself needs no data access, but the chat dispatcher only runs a
//    command while the record system is enabled (rs_enable and a server id),
//    like the legacy proxy that only started with a data connection

#include "rs_local.h"
#include "rs_timer.h"
#include "rs_chat.h"
#include "rs_cmdlib.h"

#include <errno.h>
#include <stdlib.h>

#if defined( USE_RECORDSYSTEM ) && defined( DEDICATED )

// exact formats of modules/challenge/challenge.c
#define RS_CHALLENGE_USAGE				"print \"^1-> ^2Usage: ^5!challenge [minutes#] | [join] | [part] | [start] | [status] \n    also: add <num>|all, remove <num>, reset, show ^7\n\""
#define RS_CHALLENGE_INIT				"print \"^1-> ^2The challenge timelimit has been chaged to ^1%i ^2minutes, to start the timer use !challenge start \n\""
#define RS_CHALLENGE_START				"print \"^1-> ^2The ^1%i ^2minute challenge has started with ^1%i ^2players! \n\""
#define RS_CHALLENGE_INPROGRESS			"print \"^1-> ^2Sorry, a challenge is already in progress \n\""
#define RS_CHALLENGE_NO_PLAYERS			"print \"^1-> ^2Sorry, a challenge cannot start without 2 players. To join use: !challenge join \n\""
#define RS_CHALLENGE_JOIN				"print \"^1-> ^7%s ^2has joined the challenge \n\""
#define RS_CHALLENGE_PART				"print \"^1-> ^7%s ^2has parted the challenge \n\""
#define RS_CHALLENGE_STATUS				"print \"^2 Current Challenge Status: ^1%i ^2players ^1%i ^2minute match \n\""
#define RS_CHALLENGE_STATUS_PLACE		"print \"^2 %s#%i ^7%-9s ^2[^7%6i^2] \""
#define RS_CHALLENGE_LINE2				"print \"^5-----------------------------------------------------^7\n\""
#define RS_CHALLENGE_RESULT				"print \"^7 Scores: ^2Team ^1RED ^2[^7%s^2]   ^2Team ^4BLUE ^2[^7%s^2] ^7\n\""
#define RS_CHALLENGE_RESULT_TIE			"print \"^7 The challenge has ended with a ^3tie^7! \n\""
#define RS_CHALLENGE_RESULT_WIN			"print \"^7 Team %s ^7has won the challenge! ^2%s ^7\n\""
#define RS_CHALLENGE_TIMELEFT			"print \"^1-> ^2There are ^1%i ^2minutes left in the challenge... \n\""
#define RS_CHALLENGE_TIMELEFT_SINGLE	"print \"^1-> ^2There is ^1%i ^2minute left in the challenge... \n\""
#define RS_CHALLENGE_END				"print \"^1-> ^2The challenge has ended! ^7\n\""

#define RS_CHALLENGE_DEFAULT_TIMELIMIT	10		// legacy DEFAULT_TIMELIMIT
#define RS_CHALLENGE_MAX_TIMELIMIT		119		// legacy "> 0 && < 120"
#define RS_CHALLENGE_MINUTE_MS			60000

typedef struct rs_chal_player_s {
	qboolean	joined;
	int			gen;			// RS_ClientGen() of the slot when it joined
	int			mstime;			// defrag time of the last finished run, 0 = none
	int			prev_flags;		// timer flags of the previous frame
} rs_chal_player_t;

static struct {
	qboolean			in_progress;
	int					timelimit;		// minutes of the next challenge
	int					minutes;		// minutes left, timelimit while idle
	int					tick_ms;		// Sys_Milliseconds() of the next minute
	rs_chal_player_t	player[MAX_CLIENTS];
} rs_challenge;


/*
===============
RS_ChallengePrint / RS_ChallengeFlush

The text of one legacy server command, appended to the packer of this module
instead of one command per line: a board of 40 players and the results of a
finished challenge used to be well above the 64 pending reliable commands of a
client, which drops every participant with "Server command overflow".  The
packer sends the text of several lines as one print command; RS_ChallengeFlush
is called at the end of every block of output and before a command finishes.
===============
*/
static rs_linepack_t rs_chal_pack;

static void RS_ChallengePrint( client_t *to, const char *fmt, ... ) {
	va_list	argptr;

	va_start( argptr, fmt );
	RS_LinePackAddV( &rs_chal_pack, to, fmt, argptr );
	va_end( argptr );
}


static void RS_ChallengeFlush( void ) {
	RS_LinePackFlush( &rs_chal_pack );
}


static int RS_ChallengePlayerCount( void ) {
	int i;
	int count = 0;

	for ( i = 0; i < MAX_CLIENTS; i++ ) {
		if ( rs_challenge.player[i].joined ) {
			count++;
		}
	}
	return count;
}


// A client that is in the world.  A slot below CS_ACTIVE is connecting, loading
// or a zombie that the engine has already dropped but not freed yet, and its
// name is the name of the player that left.
static qboolean RS_ChallengeSlotUsable( int clientNum ) {
	if ( svs.clients == NULL || clientNum < 0 || clientNum >= sv.maxclients ) {
		return qfalse;
	}
	return ( svs.clients[clientNum].state == CS_ACTIVE ) ? qtrue : qfalse;
}


static playerState_t *RS_ChallengePlayerState( int clientNum ) {
	if ( sv.state != SS_GAME || sv.gameClients == NULL || svs.clients == NULL ) {
		return NULL;
	}
	if ( clientNum < 0 || clientNum >= sv.maxclients ) {
		return NULL;
	}
	return SV_GameClientNum( clientNum );
}


// legacy GetPlayerDefragTime(): TIMER_VAR_HI in the first and TIMER_VAR_LO in
// the second short of a df_timer union whose int member is the mstime
static void RS_ChallengeResetTimes( void ) {
	int i;

	for ( i = 0; i < MAX_CLIENTS; i++ ) {
		rs_challenge.player[i].mstime = 0;
	}
}


static void RS_ChallengeClear( void ) {
	memset( &rs_challenge, 0, sizeof( rs_challenge ) );
	rs_challenge.timelimit = RS_CHALLENGE_DEFAULT_TIMELIMIT;
	rs_challenge.minutes = RS_CHALLENGE_DEFAULT_TIMELIMIT;
}


/*
===============
RS_ChallengeJoin / RS_ChallengePart
===============
*/
static void RS_ChallengeJoin( int clientNum ) {
	playerState_t	*ps;
	rs_chal_player_t *player = &rs_challenge.player[clientNum];

	player->joined = qtrue;
	player->gen = RS_ClientGen( clientNum );
	player->mstime = 0;
	// the timer flags of the frame the player joins are the reference, so a run
	// that finished before the challenge cannot count as the first result
	ps = RS_ChallengePlayerState( clientNum );
	player->prev_flags = ( ps != NULL ) ? ps->stats[RS_TIMER_FLAGS] : 0;
}


static void RS_ChallengePart( int clientNum ) {
	rs_chal_player_t *player = &rs_challenge.player[clientNum];

	player->joined = qfalse;
	player->gen = 0;
	player->mstime = 0;
	player->prev_flags = 0;
}


/*
===============
RS_ChallengePrintBoard

legacy ChallengePrintBoard(): the status line and one entry per player, two per
line, red first.  The score of a team is the average time of the players that
have one.
===============
*/
static void RS_ChallengePrintBoard( client_t *to, int *scoreRed, int *scoreBlue ) {
	int i;
	int j = 0;
	int mstimeRed = 0;
	int mstimeBlue = 0;
	int countRed = 0;
	int countBlue = 0;

	RS_ChallengePrint( to, RS_CHALLENGE_STATUS, RS_ChallengePlayerCount(), rs_challenge.minutes );

	for ( i = 0; i < MAX_CLIENTS; i++ ) {
		const rs_chal_player_t	*player = &rs_challenge.player[i];
		char					name[MAX_NAME_LENGTH];

		if ( !player->joined ) {
			continue;
		}
		j++;

		RS_ChatEscape( svs.clients[i].name, name, sizeof( name ) );

		if ( j % 2 == 0 ) {
			RS_ChallengePrint( to, RS_CHALLENGE_STATUS_PLACE, "^4     ", i, name, player->mstime );
			RS_ChallengePrint( to, "print \"\n\"" );
			if ( player->mstime != 0 ) {
				mstimeBlue += player->mstime;
				countBlue++;
			}
		} else {
			RS_ChallengePrint( to, RS_CHALLENGE_STATUS_PLACE, "^1", i, name, player->mstime );
			if ( player->mstime != 0 ) {
				mstimeRed += player->mstime;
				countRed++;
			}
		}
	}

	if ( j % 2 != 0 ) {
		RS_ChallengePrint( to, "print \"\n\"" );
	}

	if ( scoreRed != NULL ) {
		*scoreRed = ( countRed > 0 ) ? (int)( (double)mstimeRed / (double)countRed ) : 0;
	}
	if ( scoreBlue != NULL ) {
		*scoreBlue = ( countBlue > 0 ) ? (int)( (double)mstimeBlue / (double)countBlue ) : 0;
	}

	RS_ChallengeFlush();
}


/*
===============
RS_ChallengePrintResults

legacy ChallengePrintResults(): the lower average time wins, the difference is
printed with the legacy sign (-) of the winner's advantage.
===============
*/
static void RS_ChallengePrintResults( int scoreRed, int scoreBlue ) {
	char	red[RS_CMDLIB_DFTIME_LEN];
	char	blue[RS_CMDLIB_DFTIME_LEN];
	char	dif[RS_CMDLIB_DFTIME_LEN];

	RS_MStimeToDFTime( scoreRed, 0, red, sizeof( red ) );
	RS_MStimeToDFTime( scoreBlue, 0, blue, sizeof( blue ) );

	RS_ChallengePrint( NULL, RS_CHALLENGE_LINE2 );
	RS_ChallengePrint( NULL, RS_CHALLENGE_RESULT, red, blue );

	if ( scoreRed == scoreBlue ) {
		RS_ChallengePrint( NULL, RS_CHALLENGE_RESULT_TIE );
	} else if ( scoreRed > scoreBlue ) {
		// a higher average time is a slower team
		RS_MStimeToDFTime( scoreRed - scoreBlue, 1, dif, sizeof( dif ) );
		RS_ChallengePrint( NULL, RS_CHALLENGE_RESULT_WIN, "^4BLUE", dif );
	} else {
		RS_MStimeToDFTime( scoreBlue - scoreRed, 1, dif, sizeof( dif ) );
		RS_ChallengePrint( NULL, RS_CHALLENGE_RESULT_WIN, "^1RED", dif );
	}

	RS_ChallengePrint( NULL, "print \"\n\"" );

	RS_ChallengeFlush();
}


/*
===============
RS_ChallengeAnnounce

The minute left messages of the legacy worker loop, which printed the current
value at the start of every minute (the first one at the moment of the start):
"There is 1 minute left" for the last one and "There are N minutes left" for
the last five.
===============
*/
static void RS_ChallengeAnnounce( int minutes ) {
	if ( minutes == 1 ) {
		RS_ChallengePrint( NULL, RS_CHALLENGE_TIMELEFT_SINGLE, minutes );
	} else if ( minutes >= 2 && minutes <= 5 ) {
		RS_ChallengePrint( NULL, RS_CHALLENGE_TIMELEFT, minutes );
	}

	RS_ChallengeFlush();
}


static void RS_ChallengeFinish( void ) {
	int scoreRed = 0;
	int scoreBlue = 0;

	RS_ChallengePrint( NULL, RS_CHALLENGE_END );

	rs_challenge.minutes = rs_challenge.timelimit;
	rs_challenge.in_progress = qfalse;

	RS_ChallengePrintBoard( NULL, &scoreRed, &scoreBlue );
	RS_ChallengePrintResults( scoreRed, scoreBlue );
}


/*
===============
RS_ChallengeFrame

RS_Frame: the players that left the challenge, the minute ticks and the defrag
timer of the joined players.  Replaces the legacy worker thread.
===============
*/
void RS_ChallengeFrame( void ) {
	int now;
	int i;

	// a slot that disconnected, reconnected or was reused is not in the
	// challenge any more
	for ( i = 0; i < MAX_CLIENTS; i++ ) {
		rs_chal_player_t *player = &rs_challenge.player[i];

		if ( !player->joined ) {
			continue;
		}
		if ( !RS_ChallengeSlotUsable( i ) || RS_ClientGen( i ) != player->gen ) {
			RS_ChallengePart( i );
		}
	}

	if ( !rs_challenge.in_progress ) {
		return;
	}

	now = Sys_Milliseconds();
	while ( rs_challenge.in_progress && now - rs_challenge.tick_ms >= 0 ) {
		rs_challenge.tick_ms += RS_CHALLENGE_MINUTE_MS;
		rs_challenge.minutes--;

		if ( rs_challenge.minutes <= 0 ) {
			RS_ChallengeFinish();
			return;
		}
		RS_ChallengeAnnounce( rs_challenge.minutes );
	}

	// the timer stop edge of the defrag timer, like rs_demo.c reads it
	for ( i = 0; i < MAX_CLIENTS; i++ ) {
		rs_chal_player_t	*player = &rs_challenge.player[i];
		playerState_t		*ps;
		int					flags;

		if ( !player->joined ) {
			continue;
		}
		ps = RS_ChallengePlayerState( i );
		if ( ps == NULL ) {
			player->prev_flags = 0;
			continue;
		}
		flags = ps->stats[RS_TIMER_FLAGS];
		if ( ( flags & RS_TIMER_FLAG_STOP ) != ( player->prev_flags & RS_TIMER_FLAG_STOP ) &&
			!( flags & RS_TIMER_FLAG_ON ) ) {
			player->mstime = RS_TimerValue( ps );
		}
		player->prev_flags = flags;
	}
}


/*
===============
RS_ChallengeCancel

RS_MapEnd and RS_Shutdown: the players of the map that is left are gone, so the
challenge is dropped without a message.
===============
*/
void RS_ChallengeCancel( void ) {
	if ( rs_challenge.in_progress ) {
		RS_Printf( "challenge: the running challenge was cancelled by the map change\n" );
	}
	RS_ChallengeClear();
}


static void RS_ChallengeAddPlayer( client_t *cl, qboolean show, int clientNum ) {
	char name[MAX_NAME_LENGTH];

	if ( !RS_ChallengeSlotUsable( clientNum ) ) {
		return;
	}
	RS_ChallengeJoin( clientNum );
	RS_ChatEscape( svs.clients[clientNum].name, name, sizeof( name ) );
	RS_ChallengePrint( show ? NULL : cl, RS_CHALLENGE_JOIN, name );
}


static void RS_ChallengeRemovePlayer( client_t *cl, qboolean show, int clientNum ) {
	char name[MAX_NAME_LENGTH];

	if ( !RS_ChallengeSlotUsable( clientNum ) ) {
		return;
	}
	RS_ChatEscape( svs.clients[clientNum].name, name, sizeof( name ) );
	RS_ChallengePart( clientNum );
	RS_ChallengePrint( show ? NULL : cl, RS_CHALLENGE_PART, name );
}


/*
===============
RS_CmdChallenge

!challenge ([minutes#] | join | part | start | status | add <num>|all |
            remove <num> | reset | show)
===============
*/
void RS_CmdChallenge( client_t *cl, int firstArg ) {
	const char	*argv[RS_CMDLIB_ARGS];
	int			argc;
	int			clientNum = RS_ClientNum( cl );
	int			i;
	int			value;
	qboolean	show = qfalse;
	qboolean	status = qfalse;
	qboolean	start = qfalse;

	if ( cl == NULL || clientNum < 0 ) {
		return;
	}

	argc = RS_CmdArgv( firstArg, argv, RS_CMDLIB_ARGS );
	if ( argc == 0 ) {
		RS_ChallengePrint( cl, RS_CHALLENGE_USAGE );
		RS_ChallengeFlush();
		RS_CommandFinished( clientNum );
		return;
	}

	for ( i = 0; i < argc; i++ ) {
		const char *word = argv[i];

		if ( !Q_stricmp( word, "show" ) ) {
			show = qtrue;

		} else if ( !Q_stricmp( word, "start" ) ) {
			start = qtrue;

		} else if ( !Q_stricmp( word, "join" ) ) {
			if ( rs_challenge.in_progress ) {
				RS_ChallengePrint( show ? NULL : cl, RS_CHALLENGE_INPROGRESS );
				RS_ChallengeFlush();
				RS_CommandFinished( clientNum );
				return;
			}
			RS_ChallengeAddPlayer( cl, show, clientNum );
			status = qtrue;

		} else if ( !Q_stricmp( word, "part" ) ) {
			if ( rs_challenge.in_progress ) {
				RS_ChallengePrint( show ? NULL : cl, RS_CHALLENGE_INPROGRESS );
				RS_ChallengeFlush();
				RS_CommandFinished( clientNum );
				return;
			}
			RS_ChallengeRemovePlayer( cl, show, clientNum );
			status = qtrue;

		} else if ( !Q_stricmp( word, "add" ) ) {
			if ( rs_challenge.in_progress ) {
				RS_ChallengePrint( show ? NULL : cl, RS_CHALLENGE_INPROGRESS );
				RS_ChallengeFlush();
				RS_CommandFinished( clientNum );
				return;
			}
			if ( i + 1 < argc ) {
				i++;
				if ( !Q_stricmp( argv[i], "all" ) ) {
					int slot;

					for ( slot = 0; slot < sv.maxclients; slot++ ) {
						RS_ChallengeAddPlayer( cl, show, slot );
					}
				} else if ( RS_ParseInt( argv[i], 0, sv.maxclients - 1, &value ) ) {
					RS_ChallengeAddPlayer( cl, show, value );
				}
				status = qtrue;
			}

		} else if ( !Q_stricmp( word, "remove" ) ) {
			if ( rs_challenge.in_progress ) {
				RS_ChallengePrint( show ? NULL : cl, RS_CHALLENGE_INPROGRESS );
				RS_ChallengeFlush();
				RS_CommandFinished( clientNum );
				return;
			}
			if ( i + 1 < argc ) {
				i++;
				if ( RS_ParseInt( argv[i], 0, sv.maxclients - 1, &value ) ) {
					RS_ChallengeRemovePlayer( cl, show, value );
				}
				status = qtrue;
			}

		} else if ( !Q_stricmp( word, "status" ) ) {
			status = qtrue;

		} else if ( !Q_stricmp( word, "reset" ) ) {
			if ( rs_challenge.in_progress ) {
				RS_ChallengePrint( show ? NULL : cl, RS_CHALLENGE_INPROGRESS );
				RS_ChallengeFlush();
				RS_CommandFinished( clientNum );
				return;
			}
			// legacy ResetModule(): only while no challenge runs, and the
			// player list is dropped for everybody to see
			RS_ChallengeClear();
			show = qtrue;
			status = qtrue;

		} else if ( RS_ParseInt( word, 1, RS_CHALLENGE_MAX_TIMELIMIT, &value ) ) {
			// the timelimit of the next challenge
			rs_challenge.timelimit = value;
			if ( !rs_challenge.in_progress ) {
				rs_challenge.minutes = value;
			}
			RS_ChallengePrint( show ? NULL : cl, RS_CHALLENGE_INIT, value );
		}
	}

	if ( show ) {
		// the echo is a direct command, the packed lines of the loop go first
		RS_ChallengeFlush();
		RS_ChatEchoCommand( cl, firstArg );
	}

	if ( start ) {
		if ( rs_challenge.in_progress ) {
			RS_ChallengePrint( show ? NULL : cl, RS_CHALLENGE_INPROGRESS );
			RS_ChallengeFlush();
			RS_CommandFinished( clientNum );
			return;
		}
		if ( RS_ChallengePlayerCount() < 2 ) {
			RS_ChallengePrint( show ? NULL : cl, RS_CHALLENGE_NO_PLAYERS );
			RS_ChallengeFlush();
			RS_CommandFinished( clientNum );
			return;
		}
		RS_ChallengePrint( show ? NULL : cl, RS_CHALLENGE_START, rs_challenge.timelimit,
			RS_ChallengePlayerCount() );
		rs_challenge.in_progress = qtrue;
		rs_challenge.minutes = rs_challenge.timelimit;
		RS_ChallengeResetTimes();
		rs_challenge.tick_ms = Sys_Milliseconds() + RS_CHALLENGE_MINUTE_MS;
		// the legacy worker loop printed the message of the first minute before
		// its first sleep, so a one minute challenge says it right away
		RS_ChallengeAnnounce( rs_challenge.minutes );
		RS_ChallengeFlush();
		RS_CommandFinished( clientNum );
		return;
	}

	if ( status ) {
		RS_ChallengePrintBoard( show ? NULL : cl, NULL, NULL );
	}

	RS_ChallengeFlush();
	RS_CommandFinished( clientNum );
}

#endif // USE_RECORDSYSTEM && DEDICATED
