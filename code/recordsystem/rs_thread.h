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
// rs_thread.h -- minimal mutex, condition variable and thread wrapper

#ifndef RS_THREAD_H
#define RS_THREAD_H

#include "../qcommon/q_shared.h"

#if defined( _WIN32 )

#include <windows.h>

typedef struct rs_mutex_s {
	SRWLOCK		handle;
} rs_mutex_t;

typedef struct rs_cond_s {
	CONDITION_VARIABLE	handle;
} rs_cond_t;

typedef struct rs_thread_s {
	HANDLE		handle;
	void		*( *func )( void * );
	void		*arg;
} rs_thread_t;

#else

#include <pthread.h>

typedef struct rs_mutex_s {
	pthread_mutex_t		handle;
} rs_mutex_t;

typedef struct rs_cond_s {
	pthread_cond_t		handle;
} rs_cond_t;

typedef struct rs_thread_s {
	pthread_t	handle;
	void		*( *func )( void * );
	void		*arg;
} rs_thread_t;

#endif

// storage class of a per-thread variable
#if defined( _MSC_VER )
#define RS_THREAD_LOCAL	__declspec( thread )
#else
#define RS_THREAD_LOCAL	__thread
#endif

void RS_MutexInit( rs_mutex_t *m );
void RS_MutexDestroy( rs_mutex_t *m );
void RS_MutexLock( rs_mutex_t *m );
void RS_MutexUnlock( rs_mutex_t *m );

void RS_CondInit( rs_cond_t *c );
void RS_CondDestroy( rs_cond_t *c );
void RS_CondWait( rs_cond_t *c, rs_mutex_t *m );
void RS_CondSignal( rs_cond_t *c );
void RS_CondBroadcast( rs_cond_t *c );

// returns qfalse when the thread could not be started
qboolean RS_ThreadCreate( rs_thread_t *t, void *( *func )( void * ), void *arg );
void RS_ThreadJoin( rs_thread_t *t );

#endif // RS_THREAD_H
