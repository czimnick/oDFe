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
// rs_crypto.c -- see rs_crypto.h

#include "rs_crypto.h"

#include "../libmonocypher/monocypher.h"
#include "../libmonocypher/monocypher-ed25519.h"

#include <string.h>

static const unsigned int rs_sha256_k[64] = {
	0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
	0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
	0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
	0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
	0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
	0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
	0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
	0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2
};

#define RS_ROR( x, n )	( ( (x) >> (n) ) | ( (x) << ( 32 - (n) ) ) )

static void RS_Sha256Block( unsigned int state[8], const unsigned char block[64] ) {
	unsigned int	w[64];
	unsigned int	v[8];
	int				i;

	for ( i = 0; i < 16; i++ ) {
		w[i] = ( (unsigned int)block[i * 4] << 24 ) | ( (unsigned int)block[i * 4 + 1] << 16 ) |
			( (unsigned int)block[i * 4 + 2] << 8 ) | (unsigned int)block[i * 4 + 3];
	}
	for ( i = 16; i < 64; i++ ) {
		unsigned int s0 = RS_ROR( w[i - 15], 7 ) ^ RS_ROR( w[i - 15], 18 ) ^ ( w[i - 15] >> 3 );
		unsigned int s1 = RS_ROR( w[i - 2], 17 ) ^ RS_ROR( w[i - 2], 19 ) ^ ( w[i - 2] >> 10 );

		w[i] = w[i - 16] + s0 + w[i - 7] + s1;
	}

	memcpy( v, state, sizeof( v ) );
	for ( i = 0; i < 64; i++ ) {
		unsigned int s1 = RS_ROR( v[4], 6 ) ^ RS_ROR( v[4], 11 ) ^ RS_ROR( v[4], 25 );
		unsigned int ch = ( v[4] & v[5] ) ^ ( ~v[4] & v[6] );
		unsigned int t1 = v[7] + s1 + ch + rs_sha256_k[i] + w[i];
		unsigned int s0 = RS_ROR( v[0], 2 ) ^ RS_ROR( v[0], 13 ) ^ RS_ROR( v[0], 22 );
		unsigned int maj = ( v[0] & v[1] ) ^ ( v[0] & v[2] ) ^ ( v[1] & v[2] );
		unsigned int t2 = s0 + maj;

		v[7] = v[6];
		v[6] = v[5];
		v[5] = v[4];
		v[4] = v[3] + t1;
		v[3] = v[2];
		v[2] = v[1];
		v[1] = v[0];
		v[0] = t1 + t2;
	}
	for ( i = 0; i < 8; i++ ) {
		state[i] += v[i];
	}
}


void RS_Sha256( const void *data, size_t len, unsigned char digest[RS_SHA256_DIGEST_LEN] ) {
	unsigned int		state[8] = {
		0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19
	};
	const unsigned char	*p = (const unsigned char *)data;
	unsigned char		tail[128];
	size_t				rest = len;
	size_t				tailLen;
	unsigned long long	bits = (unsigned long long)len * 8;
	int					i;

	while ( rest >= 64 ) {
		RS_Sha256Block( state, p );
		p += 64;
		rest -= 64;
	}

	// the last partial block, the 0x80 marker and the 64 bit length
	memset( tail, 0, sizeof( tail ) );
	if ( rest > 0 ) {
		memcpy( tail, p, rest );
	}
	tail[rest] = 0x80;
	tailLen = ( rest < 56 ) ? 64 : 128;
	for ( i = 0; i < 8; i++ ) {
		tail[tailLen - 1 - i] = (unsigned char)( bits >> ( 8 * i ) );
	}
	RS_Sha256Block( state, tail );
	if ( tailLen == 128 ) {
		RS_Sha256Block( state, tail + 64 );
	}

	for ( i = 0; i < 8; i++ ) {
		digest[i * 4] = (unsigned char)( state[i] >> 24 );
		digest[i * 4 + 1] = (unsigned char)( state[i] >> 16 );
		digest[i * 4 + 2] = (unsigned char)( state[i] >> 8 );
		digest[i * 4 + 3] = (unsigned char)state[i];
	}
}


void RS_HexEncode( const unsigned char *data, size_t len, char *out ) {
	static const char	hex[] = "0123456789abcdef";
	size_t				i;

	for ( i = 0; i < len; i++ ) {
		out[i * 2] = hex[data[i] >> 4];
		out[i * 2 + 1] = hex[data[i] & 15];
	}
	out[len * 2] = '\0';
}


void RS_Sha256Hex( const void *data, size_t len, char hex[RS_SHA256_HEX_LEN] ) {
	unsigned char digest[RS_SHA256_DIGEST_LEN];

	RS_Sha256( data, len, digest );
	RS_HexEncode( digest, sizeof( digest ), hex );
}


void RS_Ed25519PublicKey( const unsigned char seed[RS_ED25519_SEED_LEN],
	unsigned char publicKey[RS_ED25519_PUBLIC_LEN] ) {
	unsigned char	secret[64];
	unsigned char	seedCopy[RS_ED25519_SEED_LEN];

	// crypto_ed25519_key_pair wipes its seed argument
	memcpy( seedCopy, seed, sizeof( seedCopy ) );
	crypto_ed25519_key_pair( secret, publicKey, seedCopy );
	RS_SecureZero( secret, sizeof( secret ) );
}


void RS_Ed25519Sign( const unsigned char seed[RS_ED25519_SEED_LEN], const void *msg, size_t len,
	unsigned char signature[RS_ED25519_SIGNATURE_LEN] ) {
	unsigned char	secret[64];
	unsigned char	publicKey[RS_ED25519_PUBLIC_LEN];
	unsigned char	seedCopy[RS_ED25519_SEED_LEN];

	memcpy( seedCopy, seed, sizeof( seedCopy ) );
	crypto_ed25519_key_pair( secret, publicKey, seedCopy );
	crypto_ed25519_sign( signature, secret, (const uint8_t *)msg, len );
	RS_SecureZero( secret, sizeof( secret ) );
}


void RS_Base64UrlEncode( const unsigned char *data, size_t len, char *out ) {
	static const char	alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
	size_t				i = 0;
	size_t				o = 0;

	while ( i + 3 <= len ) {
		unsigned int v = ( (unsigned int)data[i] << 16 ) | ( (unsigned int)data[i + 1] << 8 ) | data[i + 2];

		out[o++] = alphabet[( v >> 18 ) & 63];
		out[o++] = alphabet[( v >> 12 ) & 63];
		out[o++] = alphabet[( v >> 6 ) & 63];
		out[o++] = alphabet[v & 63];
		i += 3;
	}
	if ( len - i == 1 ) {
		unsigned int v = (unsigned int)data[i] << 16;

		out[o++] = alphabet[( v >> 18 ) & 63];
		out[o++] = alphabet[( v >> 12 ) & 63];
	} else if ( len - i == 2 ) {
		unsigned int v = ( (unsigned int)data[i] << 16 ) | ( (unsigned int)data[i + 1] << 8 );

		out[o++] = alphabet[( v >> 18 ) & 63];
		out[o++] = alphabet[( v >> 12 ) & 63];
		out[o++] = alphabet[( v >> 6 ) & 63];
	}
	out[o] = '\0';
}


void RS_SecureZero( void *data, size_t len ) {
	volatile unsigned char *p = (volatile unsigned char *)data;

	while ( len-- > 0 ) {
		*p++ = 0;
	}
}
