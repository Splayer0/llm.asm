; ============================================================================
; net/remote_bss.inc - BSS for the BMNET_REMOTE engine and the shared TCP
; client state it uses (normally only the model loader has these).
; Included only when BMNET_REMOTE is defined. Needs reserve_align in scope.
; ============================================================================

%ifdef BMNET_REMOTE

; --- tcpc_* (mirrors load/load_bss.inc, without GGUF/loader state) ---
reserve_align 16
tcpc_state: resb 1
tcpc_ack_due: resb 1
tcpc_rport: resw 1
tcpc_lport: resw 1
resw 1
tcpc_rip: resd 1
tcpc_snd_nxt: resd 1
tcpc_snd_una: resd 1
tcpc_rcv_nxt: resd 1
tcpc_unacked: resd 1
tcpc_delivered: resq 1
tcpc_ooo: resq 1
tcpc_consumer: resq 1
tcpc_place: resq 1
tcpc_skip: resq 1
tcpc_nranges: resd 1
resd 1
tcpc_ranges: resq 2 * TCPC_RANGES
tcpc_seg_buf: resb 2048
reserve_align 16

; --- remote engine state ---
remote_req:     resb RM_REQ_CAP
remote_tx:      resb RM_TX_CAP
remote_body:    resb RM_BODY_CAP
remote_answer:  resb RM_ANSWER_CAP
remote_req_len: resd 1
resd 1
remote_tx_len:  resd 1
resd 1
remote_body_len: resq 1
remote_raw_off: resq 1                 ; absolute stream offset consumed so far
remote_status:  resd 1
remote_phase:   resb 1
resb 3
remote_cur_req:   resq 1           ; HREQ* for the in-flight generation
remote_cur_stats: resq 1           ; stats* for the in-flight generation

%endif ; BMNET_REMOTE
