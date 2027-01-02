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
; Runtime provider config (entered via POST /v1/upstream, RAM-only).
; When remote_tls_upstream_ip is non-zero, it overrides REMOTE_TLS_SRV_IP;
; when remote_tls_upstream_host_len is non-zero, it overrides REMOTE_TLS_HOST
; for SNI and the HTTP Host header.
remote_tls_upstream_ip:     resd 1       ; runtime provider IP (NBO), 0 = use build-time
remote_tls_upstream_host:   resb 256     ; runtime provider hostname
remote_tls_upstream_host_len: resq 1     ; length of runtime hostname
; Runtime protocol selection (entered via POST /v1/upstream, RAM-only).
; 0 = OpenAI-compatible (/v1/chat/completions, Authorization: Bearer)
; 1 = Anthropic (/v1/messages, x-api-key, anthropic-version)
remote_tls_protocol:    resb 1           ; 0=openai, 1=anthropic
remote_tls_buf:      resb 16384           ; decrypted chunk bounce
key_buf:             resb 8               ; ConIn->ReadKey key buffer
; In-guest chat TUI state (Phase 4)
chat_inbuf:          resb 256             ; input line buffer
chat_inlen:          resq 1               ; bytes in input buffer
chat_cursor_pos:     resq 1               ; cursor position within input buffer
tmp_insert_char:     resb 1               ; temp char for insert
chat_msg_count:      resq 1               ; number of stored messages
chat_scroll:         resq 1               ; scroll offset (0 = newest message)
chat_provider:       resb 64             ; provider name for header
chat_provider_len:   resq 1               ; length of provider name
chat_msg_role:       resb 32              ; per-message role (0=user, 1=assistant)
chat_msg_off:        resd 32              ; offset into chat_msg_text for each message
chat_msg_len:        resd 32              ; length of each message text
chat_msg_text:       resb 4096            ; message text storage (concatenated)
reserve_align 16
%endif
