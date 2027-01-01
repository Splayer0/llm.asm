; ============================================================================
; net/remote_data.inc - strings for the BMNET_REMOTE engine (net/remote_engine.inc).
; Included only when BMNET_REMOTE is defined (in the data section).
; ============================================================================

%ifdef BMNET_REMOTE

REMOTE_MODEL: db 'qwen4-35b-a3b',0
REMOTE_MODEL_LEN equ $-REMOTE_MODEL-1

k_rm_head:      db 'POST /v1/chat/completions HTTP/1.1',13,10,'Host: ',0
k_rm_tail:      db 13,10,'Content-Type: application/json',13,10,'Connection: close',13,10,'Content-Length: ',0
k_rm_head_end:  db 13,10,13,10,0

k_rm_req_open:  db '{"model":"',0
k_rm_req_mid1:  db '","max_tokens":',0
k_rm_req_mid2:  db ',"stream":false,"messages":[',0
k_rm_req_close: db ']}',0
k_rm_comma:     db ',',0
k_rm_msg_open:  db '{"role":"',0
k_rm_content_open: db '","content":"',0
k_rm_msg_close: db '"}',0
k_rm_role_sys:  db 'system',0
k_rm_role_user: db 'user',0
k_rm_role_asst: db 'assistant',0

; match the quoted key so "reasoning_content" never false-triggers "content"
k_rm_key_content:   db '"content"',0
K_RM_KEY_CONTENT_LEN equ $-k_rm_key_content-1
k_rm_key_reasoning: db '"reasoning_content"',0
K_RM_KEY_REASONING_LEN equ $-k_rm_key_reasoning-1
k_rm_key_ptok:      db '"prompt_tokens"',0
K_RM_KEY_PTOK_LEN equ $-k_rm_key_ptok-1
k_rm_key_ctok:      db '"completion_tokens"',0
K_RM_KEY_CTOK_LEN equ $-k_rm_key_ctok-1
k_rm_key_finish:    db '"finish_reason"',0
K_RM_KEY_FINISH_LEN equ $-k_rm_key_finish-1
; Anthropic response keys
k_rm_key_ant_itok:   db '"input_tokens"',0
K_RM_KEY_ANITOK_LEN equ $-k_rm_key_ant_itok-1
k_rm_key_ant_ctok:   db '"output_tokens"',0
K_RM_KEY_ANCTOK_LEN equ $-k_rm_key_ant_ctok-1
k_rm_key_ant_sreason: db '"stop_reason"',0
K_RM_KEY_ANSREASON_LEN equ $-k_rm_key_ant_sreason-1
k_rm_key_ant_text:   db '"text"',0
K_RM_KEY_ANTEXT_LEN equ $-k_rm_key_ant_text-1
k_rm_key_ant_type:   db '"type":"text"',0
K_RM_KEY_ANTYPE_LEN equ $-k_rm_key_ant_type-1
; Protocol comparison strings (no quotes, raw value)
k_ant_str:    db 'anthropic',0
k_openai_str: db 'openai',0
k_rm_finish_length: db '"length"',0
K_RM_FINISH_LEN equ $-k_rm_finish_length-1

k_rm_err:           db '[error: upstream endpoint unavailable]',0
K_RM_ERR_LEN equ $-k_rm_err-1


%ifdef BMNET_REMOTE_TLS
REMOTE_TLS_HOST:    db 'muxrouter.arthurus36.cloud',0
REMOTE_TLS_HOST_LEN equ $-REMOTE_TLS_HOST-1

%ifndef REMOTE_TLS_SRV_IP
%define REMOTE_TLS_SRV_IP  0x972b1568    ; 104.21.43.151 (muxrouter Cloudflare anycast), NBO
%endif
%ifndef REMOTE_TLS_SRV_PORT
%define REMOTE_TLS_SRV_PORT 443
%endif
k_rm_head_tls:      db 'POST /v1/chat/completions HTTP/1.1',13,10,'Host: muxrouter.arthurus36.cloud',13,10,'Authorization: Bearer ',0
k_rm_head_tls_pre:  db 'POST /v1/chat/completions HTTP/1.1',13,10,'Host: ',0
k_rm_head_tls_post: db 13,10,'Authorization: Bearer ',0
k_rm_head_tls_ant_pre: db 'POST /v1/messages HTTP/1.1',13,10,'Host: ',0
k_rm_head_tls_ant_mid: db 13,10,'x-api-key: ',0
k_rm_head_tls_ant_ver: db 13,10,'anthropic-version: 2023-06-01',0
k_rm_tail_tls:      db 13,10,'Content-Type: application/json',13,10,'Connection: close',13,10,'Content-Length: ',0
k_rm_head_end_tls:  db 13,10,13,10,0
k_rm_err_tls:       db '[error: upstream endpoint unavailable or certificate invalid]',0
K_RM_ERR_TLS_LEN equ $-k_rm_err_tls-1
remote_tls_blob: incbin "build/remote-tls/mbedtls.bin"
k_tls_dbg_loaded: db 'TLS: blob loaded',13,10,0
k_tls_dbg_conn: db 'TLS: tcp connect ok',13,10,0
k_tls_dbg_connfail: db 'TLS: tcp connect FAILED',13,10,0
k_tls_dbg_openfail: db 'TLS: open FAILED',13,10,0
k_tls_dbg_code: db 'TLS: last_error=0x',0
k_tls_dbg_mbed: db ' mbedtls_err=0x',0
k_tls_dbg_alert: db ' TLS: alert level=0x',0
k_tls_dbg_alert2: db ' desc=0x',0
k_tls_dbg_rxbytes: db 'TLS: rx staged bytes=0x',0
k_tls_dbg_sp: db ' ',0
k_dbg_consume: db 'TLS: consume len=0x',0
k_tls_dbg_stage: db 'TLS: staged at=0x',0
k_tls_dbg_openok: db 'TLS: open ok',13,10,0
k_tls_dbg_writefail: db 'TLS: write FAILED',13,10,0
k_tls_dbg_written: db 'TLS: written bytes=0x',0
k_tls_dbg_readfail: db 'TLS: read FAILED',13,10,0
k_tls_dbg_readdone: db 'TLS: read done bytes=0x',0
k_tls_dbg_splitfail: db 'TLS: header split FAILED',13,10,0
k_tls_dbg_status: db 'TLS: upstream status=0x',0
k_upstream_key_pat: db '"key":"',0
K_UPSTREAM_KEY_PAT_LEN equ $-k_upstream_key_pat-1
; In-guest chat TUI strings (Phase 4)
k_tui_title:   db 'llm.asm :: Bare-Metal Chat TUI',0
k_tui_provider:db 'Provider: ',0
k_tui_status_conn: db 'Status: connected',0
k_tui_status_nokey: db 'Status: no key set (POST /v1/upstream)',0
k_tui_prompt:  db '> ',0
k_tui_user:    db 'you: ',0
k_tui_asst:    db 'assistant: ',0
k_tui_enter:   db '(Enter to send, Esc to quit)',0
k_tui_err_send:db '[send failed]',0
k_tui_err_nokey:db '[no upstream key set]',0
%endif

%endif ; BMNET_REMOTE
