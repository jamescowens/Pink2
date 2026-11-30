// Derived from OpenSSL 1.1.1k (crypto/asn1/tasn_dec.c, crypto/asn1/asn1_lib.c,
// crypto/asn1/x_bignum.c):
//   Copyright 1995-2020 The OpenSSL Project Authors. All Rights Reserved.
// Cut down to the ECDSA_SIG structure for Pinkcoin:
//   Copyright (c) 2026 The Pinkcoin developers
//
// This file is licensed under the OpenSSL license (the OpenSSL License and the
// original SSLeay License, both below), as its OpenSSL sources are; the rest of
// Pinkcoin is under the MIT/X11 license in COPYING.
//
//
//   LICENSE ISSUES
//   ==============
//
//   The OpenSSL toolkit stays under a double license, i.e. both the conditions of
//   the OpenSSL License and the original SSLeay license apply to the toolkit.
//   See below for the actual license texts.
//
//   OpenSSL License
//   ---------------
//
// /* ====================================================================
//  * Copyright (c) 1998-2019 The OpenSSL Project.  All rights reserved.
//  *
//  * Redistribution and use in source and binary forms, with or without
//  * modification, are permitted provided that the following conditions
//  * are met:
//  *
//  * 1. Redistributions of source code must retain the above copyright
//  *    notice, this list of conditions and the following disclaimer.
//  *
//  * 2. Redistributions in binary form must reproduce the above copyright
//  *    notice, this list of conditions and the following disclaimer in
//  *    the documentation and/or other materials provided with the
//  *    distribution.
//  *
//  * 3. All advertising materials mentioning features or use of this
//  *    software must display the following acknowledgment:
//  *    "This product includes software developed by the OpenSSL Project
//  *    for use in the OpenSSL Toolkit. (http://www.openssl.org/)"
//  *
//  * 4. The names "OpenSSL Toolkit" and "OpenSSL Project" must not be used to
//  *    endorse or promote products derived from this software without
//  *    prior written permission. For written permission, please contact
//  *    openssl-core@openssl.org.
//  *
//  * 5. Products derived from this software may not be called "OpenSSL"
//  *    nor may "OpenSSL" appear in their names without prior written
//  *    permission of the OpenSSL Project.
//  *
//  * 6. Redistributions of any form whatsoever must retain the following
//  *    acknowledgment:
//  *    "This product includes software developed by the OpenSSL Project
//  *    for use in the OpenSSL Toolkit (http://www.openssl.org/)"
//  *
//  * THIS SOFTWARE IS PROVIDED BY THE OpenSSL PROJECT ``AS IS'' AND ANY
//  * EXPRESSED OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
//  * IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR
//  * PURPOSE ARE DISCLAIMED.  IN NO EVENT SHALL THE OpenSSL PROJECT OR
//  * ITS CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL,
//  * SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT
//  * NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES;
//  * LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION)
//  * HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT,
//  * STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE)
//  * ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED
//  * OF THE POSSIBILITY OF SUCH DAMAGE.
//  * ====================================================================
//  *
//  * This product includes cryptographic software written by Eric Young
//  * (eay@cryptsoft.com).  This product includes software written by Tim
//  * Hudson (tjh@cryptsoft.com).
//  *
//  */
//
//  Original SSLeay License
//  -----------------------
//
// /* Copyright (C) 1995-1998 Eric Young (eay@cryptsoft.com)
//  * All rights reserved.
//  *
//  * This package is an SSL implementation written
//  * by Eric Young (eay@cryptsoft.com).
//  * The implementation was written so as to conform with Netscapes SSL.
//  *
//  * This library is free for commercial and non-commercial use as long as
//  * the following conditions are aheared to.  The following conditions
//  * apply to all code found in this distribution, be it the RC4, RSA,
//  * lhash, DES, etc., code; not just the SSL code.  The SSL documentation
//  * included with this distribution is covered by the same copyright terms
//  * except that the holder is Tim Hudson (tjh@cryptsoft.com).
//  *
//  * Copyright remains Eric Young's, and as such any Copyright notices in
//  * the code are not to be removed.
//  * If this package is used in a product, Eric Young should be given attribution
//  * as the author of the parts of the library used.
//  * This can be in the form of a textual message at program startup or
//  * in documentation (online or textual) provided with the package.
//  *
//  * Redistribution and use in source and binary forms, with or without
//  * modification, are permitted provided that the following conditions
//  * are met:
//  * 1. Redistributions of source code must retain the copyright
//  *    notice, this list of conditions and the following disclaimer.
//  * 2. Redistributions in binary form must reproduce the above copyright
//  *    notice, this list of conditions and the following disclaimer in the
//  *    documentation and/or other materials provided with the distribution.
//  * 3. All advertising materials mentioning features or use of this software
//  *    must display the following acknowledgement:
//  *    "This product includes cryptographic software written by
//  *     Eric Young (eay@cryptsoft.com)"
//  *    The word 'cryptographic' can be left out if the rouines from the library
//  *    being used are not cryptographic related :-).
//  * 4. If you include any Windows specific code (or a derivative thereof) from
//  *    the apps directory (application code) you must include an acknowledgement:
//  *    "This product includes software written by Tim Hudson (tjh@cryptsoft.com)"
//  *
//  * THIS SOFTWARE IS PROVIDED BY ERIC YOUNG ``AS IS'' AND
//  * ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
//  * IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
//  * ARE DISCLAIMED.  IN NO EVENT SHALL THE AUTHOR OR CONTRIBUTORS BE LIABLE
//  * FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL
//  * DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS
//  * OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION)
//  * HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT
//  * LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY
//  * OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF
//  * SUCH DAMAGE.
//  *
//  * The licence and distribution terms for any publically available version or
//  * derivative of this code cannot be changed.  i.e. this code cannot simply be
//  * copied and put under another distribution licence
//  * [including the GNU Public Licence.]
//  */
//

#include "ecdsasig.h"

#include <limits.h>

// This is OpenSSL 1.1.1k's decoder for an ECDSA signature, lifted out of OpenSSL
// and cut down to the one structure it decodes here, so that a signature decodes
// the same way whatever OpenSSL the binary links:
//
//   crypto/ec/ec_asn1.c     ECDSA_SIG ::= SEQUENCE { r CBIGNUM, s CBIGNUM }
//   crypto/asn1/asn1_lib.c  ASN1_get_object, asn1_get_length
//   crypto/asn1/tasn_dec.c  asn1_item_embed_d2i (the SEQUENCE case),
//                           asn1_template_noexp_d2i, asn1_d2i_ex_primitive,
//                           asn1_check_tlen, asn1_check_eoc
//   crypto/asn1/x_bignum.c  bn_c2i (BN_bin2bn of the content octets)
//
// The control flow and the checks are OpenSSL's, in its order; each function
// names the one it comes from. What is left out never runs for ECDSA_SIG: other
// item types, tagging and OPTIONAL fields, and the ASN1_TLC header cache. Every
// header lookup on this path expects a tag and is not OPTIONAL, so OpenSSL clears
// the cache on a match, on a mismatch and on an error alike, and the cache never
// answers a lookup. Two checks cannot fail when called from here: max-- < 1 in
// asn1_get_length (the caller has already checked max) and the definite-length
// check in asn1_check_tlen (ASN1_get_object has already flagged that with 0x80).
// They stay, as OpenSSL has them, so the lift can be read against the original.
// Like OpenSSL, the decoder reads one element, the SEQUENCE. It uses long, as
// OpenSSL does; with any input shorter than 2^31 bytes the result is the same
// whatever the size of long.
//
// The names are OpenSSL's, except that those <openssl/asn1.h> also declares
// (ASN1_get_object and the V_ASN1_ constants) carry a lift_ or LIFT_ prefix, so
// this file still builds if that header is ever included in it.

namespace {

const int LIFT_V_ASN1_CONSTRUCTED = 0x20;
const int LIFT_V_ASN1_PRIMITIVE_TAG = 0x1f;
const int LIFT_V_ASN1_PRIVATE = 0xc0;   // the class bits
const int LIFT_V_ASN1_UNIVERSAL = 0x00;
const int LIFT_V_ASN1_INTEGER = 2;
const int LIFT_V_ASN1_SEQUENCE = 16;

// asn1_lib.c: asn1_get_length
bool asn1_get_length(const unsigned char** pp, int* inf, long* rl, long max)
{
    const unsigned char* p = *pp;
    unsigned long ret = 0;
    int i;

    if (max-- < 1)
        return false;
    if (*p == 0x80) {
        *inf = 1;
        p++;
    } else {
        *inf = 0;
        i = *p & 0x7f;
        if (*p++ & 0x80) {
            if (max < i + 1)
                return false;
            /* Skip leading zeroes */
            while (i > 0 && *p == 0) {
                p++;
                i--;
            }
            if (i > (int)sizeof(long))
                return false;
            while (i > 0) {
                ret <<= 8;
                ret |= *p++;
                i--;
            }
            if (ret > LONG_MAX)
                return false;
        } else
            ret = i;
    }
    *pp = p;
    *rl = (long)ret;
    return true;
}

// asn1_lib.c: ASN1_get_object. Returns the constructed bit (0x20), 1 for an
// indefinite length, and 0x80 for an error or a length past the input.
int lift_ASN1_get_object(const unsigned char** pp, long* plength, int* ptag, int* pclass, long omax)
{
    int i, ret;
    long l;
    const unsigned char* p = *pp;
    int tag, xclass, inf;
    long max = omax;

    if (!max)
        goto err;
    ret = (*p & LIFT_V_ASN1_CONSTRUCTED);
    xclass = (*p & LIFT_V_ASN1_PRIVATE);
    i = *p & LIFT_V_ASN1_PRIMITIVE_TAG;
    if (i == LIFT_V_ASN1_PRIMITIVE_TAG) { /* high-tag */
        p++;
        if (--max == 0)
            goto err;
        l = 0;
        while (*p & 0x80) {
            l <<= 7L;
            l |= *(p++) & 0x7f;
            if (--max == 0)
                goto err;
            if (l > (INT_MAX >> 7L))
                goto err;
        }
        l <<= 7L;
        l |= *(p++) & 0x7f;
        tag = (int)l;
        if (--max == 0)
            goto err;
    } else {
        tag = i;
        p++;
        if (--max == 0)
            goto err;
    }
    *ptag = tag;
    *pclass = xclass;
    if (!asn1_get_length(&p, &inf, plength, max))
        goto err;

    if (inf && !(ret & LIFT_V_ASN1_CONSTRUCTED))
        goto err;

    if (*plength > (omax - (p - *pp))) {
        /*
         * Set this so that even if things are not long enough the values are
         * set correctly
         */
        ret |= 0x80;
    }
    *pp = p;
    return ret | inf;
 err:
    return 0x80;
}

// tasn_dec.c: asn1_check_tlen, for an expected UNIVERSAL tag, not OPTIONAL, with
// the header read afresh (see above).
bool asn1_check_tlen(long* olen, char* inf, char* cst, const unsigned char** in, long len, int exptag)
{
    int i;
    int ptag, pclass;
    long plen;
    const unsigned char *p, *q;
    p = *in;
    q = p;

    i = lift_ASN1_get_object(&p, &plen, &ptag, &pclass, len);
    /*
     * If definite length, and no error, length + header can't exceed
     * total amount of data available.
     */
    if (!(i & 0x81) && ((plen + (p - q)) > len))
        return false;

    if (i & 0x80)
        return false;
    if ((exptag != ptag) || (LIFT_V_ASN1_UNIVERSAL != pclass))
        return false;

    if (i & 1)
        plen = len - (p - q);

    if (inf)
        *inf = i & 1;

    if (cst)
        *cst = i & LIFT_V_ASN1_CONSTRUCTED;

    if (olen)
        *olen = plen;

    *in = p;
    return true;
}

// tasn_dec.c: asn1_check_eoc
bool asn1_check_eoc(const unsigned char** in, long len)
{
    const unsigned char* p;
    if (len < 2)
        return false;
    p = *in;
    if (!p[0] && !p[1]) {
        *in += 2;
        return true;
    }
    return false;
}

// tasn_dec.c: asn1_d2i_ex_primitive for a CBIGNUM (an INTEGER, not OPTIONAL),
// reached through asn1_template_noexp_d2i and asn1_item_embed_d2i; then
// x_bignum.c: bn_c2i, which reads the content octets as an unsigned big-endian
// number. vch gets the content octets.
bool asn1_d2i_cbignum(std::vector<unsigned char>& vch, const unsigned char** in, long inlen)
{
    long plen;
    char cst, inf;
    const unsigned char* p;
    const unsigned char* cont;
    long len;

    p = *in;
    /* Check header */
    if (!asn1_check_tlen(&plen, &inf, &cst, &p, inlen, LIFT_V_ASN1_INTEGER))
        return false;
    if (cst) {
        /* ASN1_R_TYPE_NOT_PRIMITIVE: a constructed INTEGER */
        return false;
    }
    cont = p;
    len = plen;
    p += plen;

    /* bn_c2i: BN_bin2bn(cont, len) */
    vch.assign(cont, cont + len);

    *in = p;
    return true;
}

} // namespace

// tasn_dec.c: ASN1_item_d2i -> asn1_item_embed_d2i, the SEQUENCE case, for
// ECDSA_SIG: d2i_ECDSA_SIG(&sig, &pch, nLen).
bool DecodeECDSASig(const unsigned char* pch, size_t nLen, std::vector<unsigned char>& vchR, std::vector<unsigned char>& vchS)
{
    if (nLen > (size_t)LONG_MAX)
        return false;
    const unsigned char* p = pch;
    const unsigned char* q;
    long len = (long)nLen;
    char seq_eoc, seq_nolen, cst;
    std::vector<unsigned char>* fields[2] = { &vchR, &vchS };
    const int tcount = 2;
    int i;

    /* Get SEQUENCE length and update len, p */
    if (!asn1_check_tlen(&len, &seq_eoc, &cst, &p, len, LIFT_V_ASN1_SEQUENCE))
        return false;
    /* If indefinite we don't do a length check */
    seq_nolen = seq_eoc;
    if (!cst) {
        /* ASN1_R_SEQUENCE_NOT_CONSTRUCTED */
        return false;
    }

    /* Get each field entry */
    for (i = 0; i < tcount; i++) {
        /* Have we ran out of data? */
        if (!len)
            break;
        q = p;
        if (asn1_check_eoc(&p, len)) {
            if (!seq_eoc) {
                /* ASN1_R_UNEXPECTED_EOC */
                return false;
            }
            len -= p - q;
            seq_eoc = 0;
            q = p;
            break;
        }
        /* attempt to read in field (neither is OPTIONAL) */
        if (!asn1_d2i_cbignum(*fields[i], &p, len))
            return false;
        /* Update length */
        len -= p - q;
    }

    /* Check for EOC if expecting one */
    if (seq_eoc && !asn1_check_eoc(&p, len)) {
        /* ASN1_R_MISSING_EOC */
        return false;
    }
    /* Check all data read */
    if (!seq_nolen && len) {
        /* ASN1_R_SEQUENCE_LENGTH_MISMATCH */
        return false;
    }

    /*
     * If we get here we've got no more data in the SEQUENCE, however we
     * may not have read all fields: neither is OPTIONAL.
     */
    if (i < tcount) {
        /* ASN1_R_FIELD_MISSING */
        return false;
    }
    return true;
}
