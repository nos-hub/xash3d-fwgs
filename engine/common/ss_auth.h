// ss_auth.h - SourceSurge player identity (Ed25519 key pair + signed server challenge)
#ifndef SS_AUTH_H
#define SS_AUTH_H

#define SS_NONCE_LEN 32 // hex chars
#define SS_PUB_LEN   64
#define SS_SIG_LEN   128
#define SS_ID_LEN    32

qboolean SS_Random( byte *out, size_t size );
void SS_ToHex( const byte *in, size_t size, char *out ); // out: size * 2 + 1
qboolean SS_FromHex( const char *in, byte *out, size_t size ); // in must be exactly size * 2 hex chars
int SS_AuthMessage( char *out, size_t size, const char *address, const char *nonce );

#endif // SS_AUTH_H
