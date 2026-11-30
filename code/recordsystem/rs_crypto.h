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
// rs_crypto.h -- the few primitives of the register-server signature: SHA-256
// (FIPS 180-4), hex and base64url text, and the Ed25519 server key (RFC 8032, on
// top of the vendored Monocypher).  Pure, no engine dependency.

#ifndef RS_CRYPTO_H
#define RS_CRYPTO_H

#include <stddef.h>

#define RS_SHA256_DIGEST_LEN	32
#define RS_SHA256_HEX_LEN		65	// 64 characters and the terminator

void RS_Sha256( const void *data, size_t len, unsigned char digest[RS_SHA256_DIGEST_LEN] );
// lower case hex of the digest of data
void RS_Sha256Hex( const void *data, size_t len, char hex[RS_SHA256_HEX_LEN] );
// lower case hex of any byte string, out needs 2 * len + 1 bytes
void RS_HexEncode( const unsigned char *data, size_t len, char *out );


#define RS_ED25519_SEED_LEN			32
#define RS_ED25519_PUBLIC_LEN		32
#define RS_ED25519_SIGNATURE_LEN	64
// base64url without padding of 32 bytes: 43 characters and the terminator
#define RS_BASE64URL_32_LEN			44

// the public key of a 32 byte seed
void RS_Ed25519PublicKey( const unsigned char seed[RS_ED25519_SEED_LEN],
	unsigned char publicKey[RS_ED25519_PUBLIC_LEN] );
// deterministic signature of msg with the key of the seed
void RS_Ed25519Sign( const unsigned char seed[RS_ED25519_SEED_LEN], const void *msg, size_t len,
	unsigned char signature[RS_ED25519_SIGNATURE_LEN] );
// base64url (RFC 4648 section 5) without padding, out needs 4 * ceil(len / 3) + 1 bytes
void RS_Base64UrlEncode( const unsigned char *data, size_t len, char *out );
// wipes secrets, not optimised away
void RS_SecureZero( void *data, size_t len );

#endif // RS_CRYPTO_H
