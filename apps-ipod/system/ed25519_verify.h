#ifndef ED25519_VERIFY_H
#define ED25519_VERIFY_H

/* sm: the signature, 64 bytes, and the message after it, n bytes together.
 * m: room for n bytes, *mlen: of the message. 0 when pk signed it. */
int ed25519_open(unsigned char *m, unsigned long long *mlen,
                 const unsigned char *sm, unsigned long long n,
                 const unsigned char *pk);

#endif
