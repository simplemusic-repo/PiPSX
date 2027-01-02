#!/usr/bin/env python3
"""The certificate authorities Mozilla trusts, for the update from GitHub.

  scripts/make-roots.py cacert.pem kernel/net/roots.bin

cacert.pem: https://curl.se/docs/caextract.html, or the one of Python's certifi
(both are Mozilla's list, MPL-2.0). The output, all numbers big-endian:
"P4RT", number of certificates (2 bytes), then for each: length, offset of the
subject in it, length of the subject (2 bytes each), the certificate (DER).
SPDX-License-Identifier: MIT"""
import base64, re, struct, sys

def tlv(d, p):
    """tag, start of the contents, end"""
    n = d[p + 1]; q = p + 2
    if n & 0x80:
        k = n & 0x7f; n = int.from_bytes(d[q:q + k], 'big'); q += k
    return d[p], q, q + n

out = []
for b in re.findall(r'-----BEGIN CERTIFICATE-----(.*?)-----END', open(sys.argv[1]).read(), re.S):
    d = base64.b64decode(b)
    p = tlv(d, tlv(d, 0)[1])[1]                 # certificate, tbsCertificate
    if d[p] == 0xa0: p = tlv(d, p)[2]           # version
    for _ in range(4): p = tlv(d, p)[2]         # serial, signature, issuer, validity
    out.append((d, p, tlv(d, p)[2] - p))
with open(sys.argv[2], 'wb') as f:
    f.write(b'P4RT' + struct.pack('>H', len(out)))
    for d, p, n in out: f.write(struct.pack('>HHH', len(d), p, n) + d)
print(len(out), 'certificates')
