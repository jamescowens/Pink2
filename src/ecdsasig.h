// Copyright (c) 2026 The Pinkcoin developers
// Distributed under the MIT/X11 software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.
#ifndef PINKCOIN_ECDSASIG_H
#define PINKCOIN_ECDSASIG_H

#include <stddef.h>
#include <vector>

// Decodes an ECDSA signature exactly as OpenSSL 1.1.1's d2i_ECDSA_SIG does,
// whatever OpenSSL is linked; the 2.4.0.0 release binaries link 1.1.1k.
// Returns false when that decoder would refuse the input. On success vchR
// and vchS hold the content octets of r and s, read as unsigned big-endian
// numbers, as OpenSSL 1.1.1 reads them.
bool DecodeECDSASig(const unsigned char* pch, size_t nLen, std::vector<unsigned char>& vchR, std::vector<unsigned char>& vchS);

#endif
