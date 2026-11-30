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
// rs_cmd_login.c -- login and logout modules
//
// The default login is the in-game device login of the API: the
// server creates a one-time code, the player confirms it on q3df.org while
// logged in there and a batch poll of the server binds the slot.  The q3df.org
// login page is the only place a password is typed, so "login <user> <pass>" is swallowed
// unless rs_login_password is 1 (the legacy module, kept for the old clients
// and the existing tests).

#include "rs_local.h"
#include "rs_chat.h"
#include "rs_cmdlib.h"

#include <stdlib.h>

#if defined( USE_RECORDSYSTEM ) && defined( DEDICATED )

#define RS_LOGIN_MAXLEN		77		// legacy MAX_LENGTH of a login argument
#define RS_LOGIN_ARG		( RS_LOGIN_MAXLEN + 1 )

// exact messages of modules/login/login.c and modules/logout/logout.c
#define RS_WEBSITE					"http://www.q3df.org/"
#define RS_LOGIN_USAGE				"chat \"^2usage: ^5/login username password^7\""
#define RS_LOGIN_HINT				"print \"^2\nIf you don't have an acount get one at %s^7\n^2Check ^5!help ^2for more commands\n\""
#define RS_LOGIN_CONFIRMATION		"chat \"^7%s^2, you are now logged in as ^7%s^2.^7\""
#define RS_LOGIN_DENIAL				"chat \"^7%s^2, wrong username/password!\""
#define RS_LOGOUT_NOT_LOGGEDIN		"chat \"^7%s^2, you are ^1NOT^2 logged in!^7 \n\""
#define RS_LOGOUT_DONE				"print \"%s^7, ^2you are now logged out...\n\""

// device login, every line is a "print" to the asking player only
#define RS_LOGIN_DEVICE_HEADER		"print \"" RS_PRINT_PREFIX " ^2Device login: open ^7%s^2 and enter this code:\n\""
// RS_LOGIN_DEMO_CODE_PREFIX carries RS_LOGIN_DEMO_MARKER, a colour code the
// client renders as nothing, so the line reads the same in the console
#define RS_LOGIN_DEVICE_CODE		RS_LOGIN_DEMO_CODE_PREFIX " ^7  %s\n\""
#define RS_LOGIN_DEVICE_VALIDITY	"print \"" RS_PRINT_PREFIX " ^2The code is valid for ^7%i^2 minutes. Type ^7!login^2 again for a new code.\n\""
#define RS_LOGIN_DEVICE_SHARE		"print \"" RS_PRINT_PREFIX " ^3Never share this code^7. Only enter it yourself on ^5%s\n\""
#define RS_LOGIN_DISABLED_HINT		"print \"" RS_PRINT_PREFIX " ^2Passwords are disabled, use the device login: type ^7!login^2 and confirm the code at ^7%s\n\""
#define RS_LOGIN_TOO_SOON			"print \"" RS_PRINT_PREFIX " ^3Command flood protection: You are too fast.\n\""
#define RS_LOGIN_TOO_MANY			"print \"" RS_PRINT_PREFIX " ^1Too many login attempts^2, try again later.\n\""
#define RS_LOGIN_UNAVAILABLE		"print \"" RS_PRINT_PREFIX " ^1login service not available (contact an admin)\n\""
#define RS_LOGIN_DENIED				"print \"" RS_PRINT_PREFIX " ^1Login denied or cancelled^2 on the website. Type ^7!login^2 to try again.\n\""
#define RS_LOGIN_EXPIRED			"print \"" RS_PRINT_PREFIX " ^1The login code expired or was already used^2. Type ^7!login^2 for a new code.\n\""
#define RS_LOGIN_NOT_APPLIED		"print \"" RS_PRINT_PREFIX " ^1The login could not be completed^2, try ^7!login^2 again.\n\""

typedef struct rs_login_s {
	char		username[RS_LOGIN_ARG];
	char		password[RS_LOGIN_ARG];		// never printed or logged
	int			server_id;
	rs_login_password_res_t	result;
	rs_err_t	err;
} rs_login_t;

typedef struct rs_logout_s {
	int			userid;
	rs_err_t	err;
} rs_logout_t;

typedef struct rs_login_start_s {
	rs_login_start_req_t	req;
	rs_login_start_res_t	res;
	int			gen;
	int			token;
	int			started;		// time(0) of the accepted start, the cleanup stamp
	rs_err_t	err;
} rs_login_start_t;

typedef struct rs_login_poll_entry_s {
	int			client_num;
	int			gen;
	int			token;
	int			id;
} rs_login_poll_entry_t;

typedef struct rs_login_poll_s {
	int			server_id;
	int			count;
	int			row_count;
	rs_err_t	err;
	rs_login_poll_entry_t	entry[RS_LOGIN_POLL_MAX];
	rs_login_poll_row_t		row[RS_LOGIN_POLL_MAX];
} rs_login_poll_t;

typedef struct rs_login_cancel_s {
	int			id;
	int			server_id;
} rs_login_cancel_t;

typedef struct rs_login_user_s {
	int			server_id;
	int			userid;
} rs_login_user_t;

// main thread: one batch poll at a time, next one after RS_LOGIN_POLL_MS
static qboolean	rs_login_poll_running;
static int		rs_login_poll_at;
// the missing table is logged once until a start works again
static qboolean	rs_login_logged_unavailable;
// the start limiter of the whole server, keyed by the bare ip of the slot.  It
// lives here and not in rs_client_t because a connect, a disconnect and a slot
// reset clear the whole slot.  It starts zeroed with the process and a new
// session keeps it, so a reconnect loop cannot reset its own history.
static rs_login_limits_t	rs_login_limits;
// time(0) of the last day-old row DELETE, 0 = never
static int		rs_login_cleanup_at;

static void RS_LoginCancelRow( int id );


/*
===============
RS_LoginPendingClear

Main thread.  The pending code is dropped.  The start rate limit is not touched
here, it lives outside the slot (rs_login_limits) and outlives the pending code.
===============
*/
static void RS_LoginPendingClear( rs_client_t *rscl ) {
	if ( rscl != NULL ) {
		memset( &rscl->login, 0, sizeof( rscl->login ) );
	}
}


// a data side without the login feature is a deployment problem for the
// player, not an outage
static qboolean RS_LoginUnavailableErr( const rs_err_t *err ) {
	return err->code == RS_ERR_UNCONFIGURED ? qtrue : qfalse;
}


// the visname is embedded in a chat server command, a quote would break it
// (legacy had the same problem)
static void RS_LoginVisnameSafe( char *visname ) {
	for ( ; *visname != '\0'; visname++ ) {
		if ( *visname == '"' ) {
			*visname = '\'';
		}
	}
}


static void RS_LoginUnavailable( client_t *cl, const char *error ) {
	if ( cl != NULL ) {
		SV_SendServerCommand( cl, RS_LOGIN_UNAVAILABLE );
	}
	if ( !rs_login_logged_unavailable ) {
		rs_login_logged_unavailable = qtrue;
		Com_Printf( "^1RecordSystem: login code service is unusable, device login unavailable: %s^7\n",
			( error != NULL && error[0] != '\0' ) ? error : "service not found" );
	}
}


/*
===============
RS_LoginStartWork

Worker thread, contract step 1 of LOGIN-DEVICE.md: the data layer invalidates the
previous code of the slot and creates a new one.
===============
*/
static void RS_LoginStartWork( rs_job_t *job ) {
	rs_login_start_t	*start = (rs_login_start_t *)RS_JobData( job );

	(void)RS_DataLoginStart( &start->req, &start->res, &start->err );
}


// the row of a start that cannot be applied belongs to nobody: the cancel of
// the disconnect ran before the id was known, so it has to go now
static void RS_LoginStartOrphan( const rs_login_start_t *start ) {
	if ( start->err.code == RS_ERR_NONE && start->res.id > 0 ) {
		RS_LoginCancelRow( start->res.id );
	}
}


static void RS_LoginStartDone( rs_job_t *job ) {
	rs_login_start_t	*start = (rs_login_start_t *)RS_JobData( job );
	int					clientNum = RS_JobClientNum( job );
	rs_client_t			*rscl;
	client_t			*cl;
	char				display[RS_LOGIN_CODE_LEN + 2];
	char				url[512];

	RS_CommandFinished( clientNum );

	if ( clientNum < 0 || clientNum >= sv.maxclients || svs.clients == NULL ) {
		RS_LoginStartOrphan( start );
		return;
	}
	cl = svs.clients + clientNum;
	rscl = RS_Client( clientNum );
	if ( rscl == NULL ) {
		RS_LoginStartOrphan( start );
		return;
	}

	// P1 generation checks: the slot was reset or a newer start replaced this one
	if ( !rscl->login.active || rscl->login.gen != RS_ClientGen( clientNum ) ||
		rscl->login.token != start->token ) {
		RS_LoginStartOrphan( start );
		return;
	}

	if ( RS_LoginUnavailableErr( &start->err ) ) {
		RS_LoginPendingClear( rscl );
		RS_LoginUnavailable( cl, start->err.text );
		return;
	}
	if ( start->err.code != RS_ERR_NONE ) {
		RS_LoginPendingClear( rscl );
		RS_CommandDBErrorReply( cl );
		Com_Printf( "^1RecordSystem: device login start for client %i failed: %s^7\n",
			clientNum, start->err.text );
		return;
	}

	rs_login_logged_unavailable = qfalse;
	if ( start->req.cleanup ) {
		// the cleanup ran in this job, the next one is due in a minute
		rs_login_cleanup_at = start->started;
	}
	rscl->login.id = start->res.id;
	rs_login_poll_at = 0;

	RS_LoginCodeDisplay( start->res.code, display, sizeof( display ) );
	RS_ChatEscape( rs_cvars.login_url->string, url, sizeof( url ) );
	SV_SendServerCommand( cl, RS_LOGIN_DEVICE_HEADER, url );
	SV_SendServerCommand( cl, RS_LOGIN_DEVICE_CODE, display );
	SV_SendServerCommand( cl, RS_LOGIN_DEVICE_VALIDITY, RS_LOGIN_CODE_SECONDS / 60 );
	SV_SendServerCommand( cl, RS_LOGIN_DEVICE_SHARE, url );
}


static void RS_LoginStartDataFree( void *data ) {
	memset( data, 0, sizeof( rs_login_start_t ) );
	free( data );
}


/*
===============
RS_LoginCancelWork / RS_LoginCancel

Best effort cancellation: the pending code is cancelled when the slot
disconnects, is reset or the server shuts down.  Never waits for the API,
a failed cancel leaves the code to expire.
===============
*/
static void RS_LoginCancelWork( rs_job_t *job ) {
	rs_login_cancel_t	*cancel = (rs_login_cancel_t *)RS_JobData( job );
	rs_err_t			err;

	(void)RS_DataLoginCancel( cancel->server_id, cancel->id, &err );
}


/*
===============
RS_LoginCancelRow

Main thread: queues the best effort cancel of one code, no result is waited
for.  Used by the slot cancel and by a start that completed for a slot that is
gone.
===============
*/
static void RS_LoginCancelRow( int id ) {
	rs_job_t			*job;
	rs_login_cancel_t	*cancel;

	if ( id <= 0 ) {
		return;
	}

	cancel = (rs_login_cancel_t *)calloc( 1, sizeof( *cancel ) );
	job = ( cancel != NULL ) ? RS_JobNew( -1, RS_LoginCancelWork, NULL ) : NULL;
	if ( job == NULL ) {
		free( cancel );
		return;
	}

	cancel->id = id;
	cancel->server_id = RS_ServerId();
	RS_JobSetData( job, cancel, NULL );
	if ( !RS_JobSubmit( job ) ) {
		// RS_JobSubmit() released the job and its data
		RS_Log( "^3RecordSystem: could not queue the cancel of login code %i^7", id );
	}
}


void RS_LoginCancel( int clientNum ) {
	rs_client_t			*rscl = RS_Client( clientNum );

	if ( rscl == NULL || !rscl->login.active ) {
		return;
	}

	RS_LoginCancelRow( rscl->login.id );
	RS_LoginPendingClear( rscl );
}


/*
===============
RS_LoginPollWork

Worker thread, contract step 2 and 3: the data layer answers for all pending
codes of this server at once and consumes the confirmed ones atomically.  The
bookkeeping call of an applied login runs in its own job after the main thread
accepted the login (RS_LoginBookkeepingWork), so a result that fails the slot
checks does not touch the account.
===============
*/
static void RS_LoginPollWork( rs_job_t *job ) {
	rs_login_poll_t	*poll = (rs_login_poll_t *)RS_JobData( job );
	int				ids[RS_LOGIN_POLL_MAX];
	int				i;

	for ( i = 0; i < poll->count; i++ ) {
		ids[i] = poll->entry[i].id;
	}
	(void)RS_DataLoginPoll( poll->server_id, ids, poll->count, poll->row, &poll->row_count,
		RS_LOGIN_POLL_MAX, &poll->err );
}


/*
===============
RS_LoginBookkeepingWork

Worker thread, the bookkeeping call of an applied device login: the account
is reported as active on this server.  It runs only after the
main thread accepted the result, so a code that fails the slot checks does not
touch the account.
===============
*/
static void RS_LoginBookkeepingWork( rs_job_t *job ) {
	rs_login_user_t	*user = (rs_login_user_t *)RS_JobData( job );
	rs_err_t		err;

	if ( !RS_DataUserTouchLogin( user->server_id, user->userid, &err ) ) {
		// the login itself is valid, only the bookkeeping failed
		RS_Log( "^1RecordSystem: login bookkeeping for userid %i failed: %s^7",
			user->userid, err.text );
	}
}


// main thread: best effort, a login that is already applied must not fail on it
static void RS_LoginBookkeepingQueue( int serverId, int userid ) {
	rs_login_user_t	*user;
	rs_job_t		*job;

	user = (rs_login_user_t *)calloc( 1, sizeof( *user ) );
	job = ( user != NULL ) ? RS_JobNew( -1, RS_LoginBookkeepingWork, NULL ) : NULL;
	if ( job == NULL ) {
		free( user );
		RS_Log( "^1RecordSystem: could not queue the login bookkeeping of userid %i^7", userid );
		return;
	}

	user->server_id = serverId;
	user->userid = userid;
	RS_JobSetData( job, user, NULL );
	if ( !RS_JobSubmit( job ) ) {
		// RS_JobSubmit() released the job and its data
		RS_Log( "^1RecordSystem: could not queue the login bookkeeping of userid %i^7", userid );
	}
}


static void RS_LoginPollDone( rs_job_t *job ) {
	rs_login_poll_t	*poll = (rs_login_poll_t *)RS_JobData( job );
	int				i;

	rs_login_poll_running = qfalse;

	if ( poll->err.code != RS_ERR_NONE ) {
		if ( RS_LoginUnavailableErr( &poll->err ) ) {
			for ( i = 0; i < MAX_CLIENTS; i++ ) {
				rs_client_t *rscl = RS_Client( i );

				if ( rscl == NULL || !rscl->login.active || rscl->login.id <= 0 ) {
					continue;
				}
				RS_LoginPendingClear( rscl );
				RS_LoginUnavailable( RS_ClientEngine( i ), poll->err.text );
			}
		}
		// any other failure keeps the codes pending: the next poll retries
		return;
	}

	rs_login_logged_unavailable = qfalse;

	for ( i = 0; i < poll->row_count; i++ ) {
		const rs_login_poll_row_t	*result = &poll->row[i];
		const rs_login_poll_entry_t	*entry = NULL;
		int							clientNum;
		int							e;
		rs_client_t					*rscl;
		client_t					*cl;

		// the row answers for the code of one entry of the request
		for ( e = 0; e < poll->count; e++ ) {
			if ( poll->entry[e].id == result->id ) {
				entry = &poll->entry[e];
				break;
			}
		}
		if ( entry == NULL ) {
			continue;
		}
		clientNum = entry->client_num;

		if ( clientNum < 0 || clientNum >= sv.maxclients || svs.clients == NULL ) {
			continue;
		}
		rscl = RS_Client( clientNum );
		if ( rscl == NULL ) {
			continue;
		}

		// P1 generation checks and the binding of the result to this start
		if ( !rscl->login.active || rscl->login.gen != entry->gen ||
			rscl->login.token != entry->token || rscl->login.id != entry->id ) {
			continue;
		}
		// the poll was made for this server id, keep the check explicit
		if ( poll->server_id != RS_ServerId() ) {
			continue;
		}

		cl = svs.clients + clientNum;

		// the slot must still come from the same host, a reconnect or a proxy
		// change has to go through !login again
		if ( strcmp( rscl->ip, rscl->login.ip ) != 0 ) {
			RS_LoginPendingClear( rscl );
			SV_SendServerCommand( cl, RS_LOGIN_NOT_APPLIED );
			continue;
		}

		switch ( result->kind ) {
		case RS_LOGIN_POLL_APPLIED:
			rscl->userid = result->userid;
			Q_strncpyz( rscl->visname, result->visname, sizeof( rscl->visname ) );
			RS_LoginVisnameSafe( rscl->visname );
			SV_SendServerCommand( NULL, RS_LOGIN_CONFIRMATION, rscl->name, rscl->visname );
			RS_LoginBookkeepingQueue( poll->server_id, result->userid );
			break;
		case RS_LOGIN_POLL_DENIED:
			SV_SendServerCommand( cl, RS_LOGIN_DENIED );
			break;
		case RS_LOGIN_POLL_FAILED:
			SV_SendServerCommand( cl, RS_LOGIN_NOT_APPLIED );
			Com_Printf( "^1RecordSystem: device login of client %i was confirmed but could not be applied^7\n", clientNum );
			break;
		case RS_LOGIN_POLL_EXPIRED:
		default:
			SV_SendServerCommand( cl, RS_LOGIN_EXPIRED );
			break;
		}
		RS_LoginPendingClear( rscl );
	}
}


/*
===============
RS_LoginFrame

Main thread, every server frame: one batch poll every RS_LOGIN_POLL_MS while
this server has a pending code.  A failed poll keeps the codes pending.
===============
*/
void RS_LoginFrame( void ) {
	rs_login_poll_entry_t	entry[RS_LOGIN_POLL_MAX];
	int						count = 0;
	int						now = Sys_Milliseconds();
	int						i;
	rs_login_poll_t			*poll;
	rs_job_t				*job;

	if ( !RS_Enabled() || rs_login_poll_running ) {
		return;
	}

	for ( i = 0; i < MAX_CLIENTS; i++ ) {
		rs_client_t *rscl = RS_Client( i );

		if ( rscl == NULL || !rscl->login.active ) {
			continue;
		}
		if ( rscl->login.id <= 0 ) {
			// the start job has not returned the id yet
			continue;
		}
		if ( count >= RS_LOGIN_POLL_MAX ) {
			break;
		}
		entry[count].client_num = i;
		entry[count].gen = rscl->login.gen;
		entry[count].token = rscl->login.token;
		entry[count].id = rscl->login.id;
		count++;
	}

	if ( count == 0 ) {
		rs_login_poll_at = 0;
		return;
	}
	if ( now < rs_login_poll_at ) {
		return;
	}

	poll = (rs_login_poll_t *)calloc( 1, sizeof( *poll ) );
	if ( poll == NULL ) {
		rs_login_poll_at = now + RS_LOGIN_POLL_MS;
		return;
	}
	poll->server_id = RS_ServerId();
	poll->count = count;
	memcpy( poll->entry, entry, sizeof( entry[0] ) * count );

	job = RS_JobNew( -1, RS_LoginPollWork, RS_LoginPollDone );
	if ( job == NULL ) {
		free( poll );
		rs_login_poll_at = now + RS_LOGIN_POLL_MS;
		return;
	}
	RS_JobSetData( job, poll, NULL );

	if ( !RS_JobSubmit( job ) ) {
		rs_login_poll_at = now + RS_LOGIN_POLL_MS;
		return;
	}
	rs_login_poll_running = qtrue;
	rs_login_poll_at = now + RS_LOGIN_POLL_MS;
}


void RS_LoginSessionReset( void ) {
	rs_login_poll_running = qfalse;
	rs_login_poll_at = 0;
	// rs_login_limits is kept on purpose: the next session must not hand a
	// fresh start budget to the addresses of the previous one
}


/*
===============
RS_LoginDeviceStart

Main thread: rate limit, capture the player name, the bare IP and the server
id, then let a worker create the code.  The pending state is set before the
job is queued, so a disconnect can cancel it and a second !login replaces it.
The limit is keyed by the bare IP (rs_login_limits), so a reconnect loop of one
host cannot create one code per connection.
===============
*/
static void RS_LoginDeviceStart( client_t *cl, int clientNum ) {
	rs_client_t		*rscl = RS_Client( clientNum );
	rs_login_start_t	*start;
	rs_job_t		*job;
	int				now = (int)time( NULL );
	int				pending = 0;
	int				i;

	// server wide cap of the pending rows, one per slot at most, before the
	// limiter so a refused start does not use up a start of the ip
	for ( i = 0; i < MAX_CLIENTS; i++ ) {
		rs_client_t *other = RS_Client( i );

		if ( other != NULL && other->login.active ) {
			pending++;
		}
	}
	if ( pending >= RS_LOGIN_PENDING_MAX ) {
		SV_SendServerCommand( cl, RS_LOGIN_TOO_MANY );
		RS_CommandFinished( clientNum );
		return;
	}

	switch ( RS_LoginLimitTry( &rs_login_limits, rscl->ip, now ) ) {
	case RS_LOGIN_START_TOO_SOON:
		SV_SendServerCommand( cl, RS_LOGIN_TOO_SOON );
		RS_CommandFinished( clientNum );
		return;
	case RS_LOGIN_START_TOO_MANY:
	case RS_LOGIN_START_SERVER_LIMIT:
		SV_SendServerCommand( cl, RS_LOGIN_TOO_MANY );
		RS_CommandFinished( clientNum );
		return;
	default:
		break;
	}

	start = (rs_login_start_t *)calloc( 1, sizeof( *start ) );
	if ( start == NULL ) {
		RS_CommandBusyReply( cl );
		RS_CommandFinished( clientNum );
		return;
	}

	job = RS_JobNew( clientNum, RS_LoginStartWork, RS_LoginStartDone );
	if ( job == NULL ) {
		free( start );
		RS_CommandBusyReply( cl );
		RS_CommandFinished( clientNum );
		return;
	}

	RS_LoginPlayerName( rscl->name, start->req.name, sizeof( start->req.name ) );
	Q_strncpyz( start->req.ip, rscl->ip, sizeof( start->req.ip ) );
	start->req.server_id = RS_ServerId();
	start->req.client_num = clientNum;
	start->req.cleanup = RS_LoginCleanupDue( rs_login_cleanup_at, now );
	start->gen = RS_ClientGen( clientNum );
	start->token = rscl->login.token + 1;
	start->started = now;

	// a new start replaces the old pending code, the worker marks its row 3
	memset( &rscl->login, 0, sizeof( rscl->login ) );
	rscl->login.active = qtrue;
	rscl->login.token = start->token;
	rscl->login.gen = start->gen;
	rscl->login.started = now;
	rscl->login.expires = now + RS_LOGIN_CODE_SECONDS;
	Q_strncpyz( rscl->login.ip, start->req.ip, sizeof( rscl->login.ip ) );

	RS_JobSetData( job, start, RS_LoginStartDataFree );
	if ( !RS_JobSubmit( job ) ) {
		RS_LoginPendingClear( rscl );
		RS_CommandBusyReply( cl );
		RS_CommandFinished( clientNum );
	}
}


/*
===============
RS_LoginWork

The legacy password login behind rs_login_password 1.
===============
*/
static void RS_LoginWork( rs_job_t *job ) {
	rs_login_t	*login = (rs_login_t *)RS_JobData( job );

	(void)RS_DataLoginPassword( login->username, login->password, login->server_id,
		&login->result, &login->err );
}


static void RS_LoginDone( rs_job_t *job ) {
	rs_login_t	*login = (rs_login_t *)RS_JobData( job );
	int			clientNum = RS_JobClientNum( job );
	rs_client_t	*rscl;
	client_t	*cl;

	RS_CommandFinished( clientNum );

	if ( clientNum < 0 || clientNum >= sv.maxclients || svs.clients == NULL ) {
		return;
	}
	rscl = RS_Client( clientNum );
	cl = svs.clients + clientNum;

	switch ( login->err.code ) {
	case RS_ERR_NONE:
		break;
	case RS_ERR_DENIED:
		SV_SendServerCommand( cl, RS_LOGIN_DENIAL, rscl->name );
		return;
	case RS_ERR_UNAVAILABLE:
		RS_CommandDBErrorReply( cl );
		Com_Printf( "^1RecordSystem: login of '%s' failed: %s^7\n", login->username, login->err.text );
		return;
	default:
		// legacy stayed silent for the player when the lookup failed
		Com_Printf( "^1RecordSystem: login query for '%s' failed: %s^7\n", login->username, login->err.text );
		return;
	}

	rscl->userid = login->result.userid;
	Q_strncpyz( rscl->visname, login->result.visname, sizeof( rscl->visname ) );
	RS_LoginVisnameSafe( rscl->visname );
	SV_SendServerCommand( NULL, RS_LOGIN_CONFIRMATION, rscl->name, rscl->visname );
}


/*
===============
RS_LoginDataFree

The job owns the login data.  Wipe the password before the allocation is
released so it does not survive in freed memory, also when the job is dropped
without running RS_LoginDone.
===============
*/
static void RS_LoginDataFree( void *data ) {
	rs_login_t *login = (rs_login_t *)data;

	memset( login->password, 0, sizeof( login->password ) );
	free( login );
}


/*
===============
RS_CmdLogin

Runs on the main thread.  Without arguments the device login starts; this is
the default.  With arguments the legacy password login is only used when
rs_login_password is 1, otherwise the words are swallowed (the command is
RS_CMD_SENSITIVE and never echoed or logged) and the player gets the device
login hint.
===============
*/
void RS_CmdLogin( client_t *cl, int firstArg ) {
	const char	*user = Cmd_Argv( firstArg );
	const char	*pass = Cmd_Argv( firstArg + 1 );
	int			clientNum = (int)( cl - svs.clients );
	rs_job_t	*job;
	rs_login_t	*login;
	char		url[512];

	if ( RS_Client( clientNum ) == NULL ) {
		return;
	}

	if ( user[0] == '\0' ) {
		RS_LoginDeviceStart( cl, clientNum );
		return;
	}

	if ( rs_cvars.login_password == NULL || !rs_cvars.login_password->integer ) {
		RS_ChatEscape( rs_cvars.login_url->string, url, sizeof( url ) );
		SV_SendServerCommand( cl, RS_LOGIN_DISABLED_HINT, url );
		RS_CommandFinished( clientNum );
		return;
	}

	if ( pass[0] == '\0' ) {
		SV_SendServerCommand( cl, RS_LOGIN_USAGE );
		SV_SendServerCommand( cl, RS_LOGIN_HINT, RS_WEBSITE );
		RS_CommandFinished( clientNum );
		return;
	}

	login = (rs_login_t *)calloc( 1, sizeof( *login ) );
	if ( login == NULL ) {
		RS_CommandBusyReply( cl );
		RS_CommandFinished( clientNum );
		return;
	}

	job = RS_JobNew( clientNum, RS_LoginWork, RS_LoginDone );
	if ( job == NULL ) {
		free( login );
		RS_CommandBusyReply( cl );
		RS_CommandFinished( clientNum );
		return;
	}

	Q_strncpyz( login->username, user, sizeof( login->username ) );
	Q_strncpyz( login->password, pass, sizeof( login->password ) );
	login->server_id = RS_ServerId();

	// a single allocation owned by the job, freed after the completion ran
	RS_JobSetData( job, login, RS_LoginDataFree );

	if ( !RS_JobSubmit( job ) ) {
		RS_CommandBusyReply( cl );
		RS_CommandFinished( clientNum );
	}
}


static void RS_LogoutWork( rs_job_t *job ) {
	rs_logout_t	*logout = (rs_logout_t *)RS_JobData( job );

	(void)RS_DataUserLogout( logout->userid, &logout->err );
}


static void RS_LogoutDone( rs_job_t *job ) {
	rs_logout_t	*logout = (rs_logout_t *)RS_JobData( job );
	int			clientNum = RS_JobClientNum( job );
	client_t	*cl = RS_ClientEngine( clientNum );

	RS_CommandFinished( clientNum );

	if ( logout->err.code != RS_ERR_NONE ) {
		Com_Printf( "^1RecordSystem: logout bookkeeping for userid %i failed: %s^7\n", logout->userid, logout->err.text );
		// a NULL client would broadcast the text to every player
		if ( cl != NULL ) {
			RS_CommandDBErrorReply( cl );
		}
	}
}


/*
===============
RS_CmdLogout

Like the legacy module: the local login is dropped whether or not the
bookkeeping call works.
===============
*/
void RS_CmdLogout( client_t *cl, int firstArg ) {
	int				clientNum = (int)( cl - svs.clients );
	rs_client_t		*rscl = RS_Client( clientNum );
	rs_job_t		*job;
	rs_logout_t		*logout;

	(void)firstArg;

	if ( rscl == NULL ) {
		return;
	}
	if ( rscl->userid == 0 ) {
		SV_SendServerCommand( cl, RS_LOGOUT_NOT_LOGGEDIN, rscl->name );
		RS_CommandFinished( clientNum );
		return;
	}

	logout = (rs_logout_t *)calloc( 1, sizeof( *logout ) );
	if ( logout == NULL ) {
		RS_CommandBusyReply( cl );
		RS_CommandFinished( clientNum );
		return;
	}

	job = RS_JobNew( clientNum, RS_LogoutWork, RS_LogoutDone );
	if ( job == NULL ) {
		free( logout );
		RS_CommandBusyReply( cl );
		RS_CommandFinished( clientNum );
		return;
	}
	logout->userid = rscl->userid;
	RS_JobSetData( job, logout, NULL );

	// the legacy module cleared the local login before the bookkeeping finished
	rscl->userid = 0;
	rscl->visname[0] = '\0';
	SV_SendServerCommand( NULL, RS_LOGOUT_DONE, rscl->name );

	if ( !RS_JobSubmit( job ) ) {
		RS_CommandBusyReply( cl );
		RS_CommandFinished( clientNum );
	}
}

#endif // USE_RECORDSYSTEM && DEDICATED
