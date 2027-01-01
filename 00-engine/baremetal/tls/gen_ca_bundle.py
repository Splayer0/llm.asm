#!/usr/bin/env python3
"""Generate tls/remote_tls_ca_full.c from the system Mozilla CA store (DER)."""
import os, re, glob, sys
from cryptography import x509
from cryptography.hazmat.primitives.serialization import Encoding

SRC = '/usr/share/ca-certificates/mozilla'
OUT = os.path.join(os.path.dirname(os.path.abspath(__file__)), 'remote_tls_ca.c')

certs = []
for f in sorted(glob.glob(SRC + '/*.crt')):
    text = open(f).read()
    m = re.search(r'-----BEGIN CERTIFICATE-----.*?-----END CERTIFICATE-----', text, re.S)
    if not m:
        print('no PEM in', f, file=sys.stderr)
        continue
    try:
        c = x509.load_pem_x509_certificates(m.group(0).encode())[0]
    except Exception as e:
        print('skip', f, e, file=sys.stderr)
        continue
    certs.append((os.path.basename(f)[:-4], c.public_bytes(Encoding.DER), c.subject.rfc4514_string()))

total = sum(len(d) for _, d, _ in certs)
print('anchors:', len(certs), 'total DER bytes:', total)

names = []
with open(OUT, 'w') as out:
    out.write('/* Auto-generated Mozilla/NSS CA root bundle (DER).\n')
    out.write(' * Public root certificates only. Source: %s on the build host.\n' % SRC)
    out.write(' * Do not edit by hand; regenerate with tls/gen_ca_bundle.py.\n')
    out.write(' */\n#include "remote_tls_ca.h"\n\n')
    for name, der, cn in certs:
        sym = 'ca_' + re.sub(r'[^a-zA-Z0-9_]', '_', name).lower() + '_der'
        out.write('/* %s\n *   subject=%s\n */\nstatic const uint8_t %s[%du] = {\n' % (name, cn, sym, len(der)))
        for i in range(0, len(der), 16):
            out.write('    ' + ', '.join('0x%02x' % b for b in der[i:i+16]) + ',\n')
        out.write('};\n\n')
        names.append((name, sym, len(der)))
    out.write('const remote_tls_ca_anchor_t remote_tls_ca_anchors[] = {\n')
    for name, sym, ln in names:
        out.write('    { "%s", %s, %du },\n' % (name, sym, ln))
    out.write('};\n\n')
    out.write('const size_t remote_tls_ca_anchor_count = %du;\n' % len(names))
print('wrote', OUT)
