; ============================================================================
; net/remote_data.inc - strings for the BMNET_REMOTE engine (net/remote_engine.inc).
; Included only when BMNET_REMOTE is defined.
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
k_rm_finish_length: db '"length"',0
K_RM_FINISH_LEN equ $-k_rm_finish_length-1

k_rm_err:           db '[error: upstream endpoint unavailable]',0
K_RM_ERR_LEN equ $-k_rm_err-1

k_rm_serving:       db 'Serving on port 8080 (remote engine -> LAN bridge). q or Esc stops.',13,10,0

%endif ; BMNET_REMOTE
