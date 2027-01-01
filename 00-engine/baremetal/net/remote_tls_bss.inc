; ============================================================================
; net/remote_tls_bss.inc - BSS for the BMNET_REMOTE_TLS direct HTTPS path.
; Included only with BMNET_REMOTE_TLS (after remote_bss.inc).
; Needs reserve_align in scope.
; ============================================================================

%ifdef BMNET_REMOTE_TLS
reserve_align 16
remote_tls_rx:       resb 65536           ; ciphertext staging (linear)
remote_tls_rx_off:   resq 1              ; absolute ciphertext bytes staged (monotonic)
remote_tls_rx_read:  resq 1              ; absolute ciphertext bytes consumed by mbedTLS
remote_tls_deadline: resq 1              ; absolute ms deadline for the whole transfer
remote_tls_base:     resq 1              ; allocated base (scratch before api set)
remote_tls_scratch:  resd 1              ; highest-address cap passed to AllocatePages
remote_tls_api:      resq 1              ; tls_client_api_t* (RTM blob vtable)
remote_tls_handle:   resq 1              ; tls_client_ctx* from tls_client_open()
remote_tls_loaded:   resb 1              ; 1 after remote_tls_blob_load ran
; tls_client_platform_t: 4 pointers + 1 void* = 40 bytes
remote_tls_plat:     resb 40
remote_tls_upstream_key: resb 4096       ; upstream key entered at runtime, RAM-only
remote_tls_buf:      resb 16384           ; decrypted chunk bounce
reserve_align 16
%endif
