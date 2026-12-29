/* Auto-generated minimal DER CA anchor bundle for *.arthurus36.cloud.
 * Public root CAs only — contains NO secrets or private keys.
 */
#ifndef REMOTE_TLS_CA_H
#define REMOTE_TLS_CA_H

#include <stddef.h>
#include <stdint.h>

typedef struct {
    const char *name;
    const uint8_t *der;
    size_t der_len;
} remote_tls_ca_anchor_t;

extern const remote_tls_ca_anchor_t remote_tls_ca_anchors[];
extern const size_t remote_tls_ca_anchor_count;

#endif /* REMOTE_TLS_CA_H */
