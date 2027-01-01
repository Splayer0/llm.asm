; ============================================================================
; net/remote_engine.inc - remote (LAN bridge) chat engine.
;
; Built only with BMNET_REMOTE=1. Speaks plain HTTP to a LAN bridge
; (tools/lan_bridge.py) that holds the upstream API key and talks HTTPS to an
; OpenAI-compatible endpoint (e.g. muxrouter). The bare-metal machine never sees
; a certificate or a bearer token.
;
; The upstream request is non-streaming; the answer text is then streamed back
; through the HREQ_STREAM_CB the HTTP layer installed (http_sse_token_cb for
; "stream": true, http_buf_token_cb for "stream": false), so both UI paths
; work unchanged.
;
; Build-time knobs (-D):
;   REMOTE_SRV_IP       bridge IP, little-endian packed (default 10.0.2.2)
;   REMOTE_SRV_PORT     bridge port (default 8124)
;
; Strings: net/remote_data.inc. Buffers: net/remote_bss.inc.
; ============================================================================

%ifdef BMNET_REMOTE

%ifndef REMOTE_SRV_IP
%define REMOTE_SRV_IP  0x0202000a          ; 10.0.2.2 (slirp host) packed LE
%endif
%ifndef REMOTE_SRV_PORT
%define REMOTE_SRV_PORT 8124
%endif
%ifdef BMNET_REMOTE_TLS
; muxrouter upstream (no guest DNS; build-time literal). Override with -D.
%ifndef REMOTE_TLS_SRV_IP
%define REMOTE_TLS_SRV_IP 0x972b1568       ; 104.21.43.151 packed LE
%endif
%ifndef REMOTE_TLS_SRV_PORT
%define REMOTE_TLS_SRV_PORT 443
%endif
%endif

%define RM_REQ_CAP      32768              ; upstream request JSON
%define RM_TX_CAP       40960              ; RM_REQ_CAP + HTTP headroom
%define RM_BODY_CAP     32768              ; raw response incl. headers
%define RM_ANSWER_CAP   16384              ; decoded answer text
%define RM_EMIT_PIECE   128                ; <= 252 (http_utf8_carry is 256 B)
%define RM_DEADLINE_MS  90000

; ---------------------------------------------------------------------------
; remote_generate_fn(rdi = HREQ*, rsi = stats*): bm_http_generate contract.
; ---------------------------------------------------------------------------
remote_generate_fn:
    push rbx
    push r12
    push r13
    push r14
    push r15
    mov r12,rdi                         ; req
    mov r13,rsi                         ; stats
    mov qword [r13+HSTAT_PROMPT_TOKS],0
    mov qword [r13+HSTAT_COMP_TOKS],0
    mov qword [r13+HSTAT_TPS10],0
    mov qword [r13+HSTAT_FINISH],2      ; abort unless proven otherwise
    mov [remote_cur_req],r12
    mov [remote_cur_stats],r13
    mov qword [remote_raw_off],0
    mov qword [remote_body_len],0
    ; ---- upstream JSON into remote_req ----
    lea rdi,[remote_req]
    lea r14,[rdi+RM_REQ_CAP-1]
    lea rsi,[k_rm_req_open]
    call http_buf_puts
    lea rsi,[REMOTE_MODEL]
    call http_buf_puts
    lea rsi,[k_rm_req_mid1]
    call http_buf_puts
    mov rax,[r12+HREQ_MAX_TOKENS]
    call http_buf_u64
    lea rsi,[k_rm_req_mid2]
    call http_buf_puts
    mov rcx,[r12+HREQ_MSG_COUNT]
    mov rbx,[r12+HREQ_MSGS_PTR]
    xor r15d,r15d                       ; message index
.msg:
    test rcx,rcx
    jz .msgs_done
    test r15,r15
    jz .no_comma
    lea rsi,[k_rm_comma]
    call http_buf_puts
.no_comma:
    lea rsi,[k_rm_msg_open]
    call http_buf_puts
    mov rax,[rbx]                       ; role (read after http_buf_puts, which clobbers al)
    cmp rax,0
    jne .mrole1
    lea rsi,[k_rm_role_sys]
    jmp .mrole_c
.mrole1:
    cmp rax,2
    jne .mrole2
    lea rsi,[k_rm_role_asst]
    jmp .mrole_c
.mrole2:
    lea rsi,[k_rm_role_user]
.mrole_c:
    call http_buf_puts
    lea rsi,[k_rm_content_open]
    call http_buf_puts
    mov rsi,[rbx+8]                     ; text ptr
    mov rdx,[rbx+16]                    ; text len
    call json_escape_append
    lea rsi,[k_rm_msg_close]
    call http_buf_puts
    inc r15
    add rbx,HTTP_MSG_ENTRY_SZ
    dec rcx
    jmp .msg
.msgs_done:
    lea rsi,[k_rm_req_close]
    call http_buf_puts
    lea rax,[remote_req]
    sub rdi,rax
    mov [remote_req_len],edi
    ; ---- POST to the bridge ----
    lea rdi,[remote_req]
    mov esi,[remote_req_len]
%ifdef BMNET_REMOTE_TLS
    call remote_post_tls
%else
    call remote_post
%endif
    test eax,eax
    jz .fail_emit
    ; ---- parse the JSON answer, emit via cb ----
    lea rdi,[remote_body]
    mov rsi,[remote_body_len]
    call remote_emit_answer
    test eax,eax
    jz .fail_emit
    call remote_parse_usage
    call remote_parse_finish
    xor eax,eax
    jmp .ret
.fail_emit:
    mov qword [r13+HSTAT_FINISH],2      ; abort
%ifdef BMNET_REMOTE_TLS
    lea rdi,[k_rm_err_tls]
    mov esi,K_RM_ERR_TLS_LEN
%else
    lea rdi,[k_rm_err]
    mov esi,K_RM_ERR_LEN
%endif
    mov rdx,[r12+HREQ_CB_CTX]
    mov rax,[r12+HREQ_STREAM_CB]
    call rax
.ret:
    pop r15
    pop r14
    pop r13
    pop r12
    pop rbx
    ret

; ---------------------------------------------------------------------------
; remote_post(rdi = request JSON, esi = request JSON length) -> eax = 1 / 0
; ---------------------------------------------------------------------------
remote_post:
    push rbx
    push r12
    push r13
    push r14
    push r15
    mov r12,rdi                         ; req ptr
    mov r13d,esi                        ; req len
    mov qword [remote_body_len],0
    mov qword [remote_raw_off],0
    ; ---- build the HTTP request in remote_tx ----
    lea rdi,[remote_tx]
    lea r14,[rdi+RM_TX_CAP-1]
    lea rsi,[k_rm_head]
    call http_buf_puts
    mov esi,REMOTE_SRV_IP
    call net_fmt_ip                     ; rax = ptr to NUL terminator in remote_tx
    mov rdi,rax
    mov byte [rdi],':'
    inc rdi
    mov eax,REMOTE_SRV_PORT
    call http_buf_u64
    lea rsi,[k_rm_tail]
    call http_buf_puts
    mov rax,r13
    call http_buf_u64
    lea rsi,[k_rm_head_end]
    call http_buf_puts
    mov rsi,r12
    mov rdx,r13
    call http_buf_putn
    lea rax,[remote_tx]
    sub rdi,rax
    mov r13d,edi                        ; total bytes to send
    ; ---- connect (active open); consumer = remote_consume ----
    mov edi,REMOTE_SRV_IP
    mov esi,REMOTE_SRV_PORT
    lea rax,[remote_place]              ; out-of-order writer (absolute offset)
    mov [tcpc_place],rax
    lea rax,[remote_skip]               ; newly-in-order byte counter
    mov [tcpc_skip],rax
    lea rdx,[remote_consume]            ; in-order consumer
    call tcpc_connect
    test eax,eax
    jz .fail
    ; ---- send in MSS-sized chunks (tcpc_send max = 1460 bytes) ----
    lea r12,[remote_tx]
.send_chunk:
    test r13d,r13d
    jz .sent
    mov ebx,1460
    cmp r13d,ebx
    cmovb ebx,r13d
    mov rdi,r12
    mov esi,ebx
    call tcpc_send
    test eax,eax
    jz .fail
    add r12,rbx
    sub r13d,ebx
    jmp .send_chunk
.sent:
    ; ---- pump until peer FIN / deadline ----
    call net_now_ms
    mov r14,rax
    add r14,RM_DEADLINE_MS              ; absolute deadline
    xor ebx,ebx                         ; last watchdog re-arm ms
.pump:
    call tcpc_pump
    mov al,[tcpc_state]
    cmp al,TCPC_PEER_FIN
    je .fin
    cmp al,TCPC_EST
    jne .fail
    call net_now_ms
    cmp rax,rbx
    jb .no_wd
    mov rbx,rax
    add rbx,500
    mov edi,WD_RUN_S
    mov esi,WD_CODE_RUN
    call watchdog                       ; keep the 60 s watchdog fed
.no_wd:
    cmp rax,r14
    jae .fail
    jmp .pump
.fin:
    call tcpc_close
    mov rax,[remote_raw_off]
    mov [remote_body_len],rax
    cmp rax,RM_BODY_CAP
    jae .no_nul
    mov byte [remote_body+rax],0
.no_nul:
    ; ---- split headers, keep body, status from status line ----
    lea rdi,[remote_body]
    mov rsi,[remote_body_len]
    call remote_split_headers
    test eax,eax
    jz .fail
    cmp dword [remote_status],200
    jne .fail
    mov eax,1
    jmp .ret
.fail:
    call tcpc_close
    xor eax,eax
.ret:
    pop r15
    pop r14
    pop r13
    pop r12
    pop rbx
    ret

; ---------------------------------------------------------------------------
; remote_consume(rdi = data, esi = len) -> eax = 1 / 0
; In-order bytes land at remote_body + [remote_raw_off]; offset advances.
; ---------------------------------------------------------------------------
remote_consume:
    push rbx
    push r12
    mov r12,rdi
    mov ebx,esi
    mov rax,[remote_raw_off]
    lea rcx,[rax+rbx]
    cmp rcx,RM_BODY_CAP
    ja .no
    lea rdi,[remote_body]
    add rdi,rax
    mov rsi,r12
    mov ecx,ebx
    rep movsb
    add [remote_raw_off],rbx
    mov eax,1
    pop r12
    pop rbx
    ret
.no:
    xor eax,eax
    pop r12
    pop rbx
    ret

; ---------------------------------------------------------------------------
; remote_place(rdi = stream offset, rsi = data, edx = len) -> eax = 1 / 0
; Out-of-order bytes are written at their absolute stream offset.
; ---------------------------------------------------------------------------
remote_place:
    mov rax,rdi                         ; stream offset
    lea rcx,[rax+rdx]                   ; end offset
    cmp rcx,RM_BODY_CAP
    ja .no
    lea rdi,[remote_body]
    add rdi,rax
    mov ecx,edx
    rep movsb
    mov eax,1
    ret
.no:
    xor eax,eax
    ret

; ---------------------------------------------------------------------------
; remote_skip(rdi = bytes): tcpc_merge hook for bytes that became in-order.
; ---------------------------------------------------------------------------
remote_skip:
    add [remote_raw_off],rdi
    ret

; ---------------------------------------------------------------------------
; remote_split_headers(rdi = raw response, rsi = raw length) -> eax = 1 / 0
; Moves the body down to remote_body base; sets [remote_body_len],
; [remote_status].
; ---------------------------------------------------------------------------
remote_split_headers:
    push rbx
    push r12
    push r13
    push r14
    push r15
    mov r12,rdi                         ; base
    mov r13,rsi                         ; total raw len
    cmp r13,16
    jb .fail
    xor r14d,r14d
.scan:
    lea rax,[r14+4]
    cmp rax,r13
    ja .fail
    cmp dword [r12+r14],0x0a0d0a0d      ; CR LF CR LF
    je .found
    inc r14
    jmp .scan
.found:
    add r14,4                           ; body starts here
    ; status line: skip "HTTP/1.x" then spaces, then the 3 digits
    lea rbx,[r12+8]
.skip_sp:
    cmp byte [rbx],' '
    jne .digits
    inc rbx
    jmp .skip_sp
.digits:
    xor eax,eax
.d:
    movzx edx,byte [rbx]
    sub edx,'0'
    cmp edx,9
    ja .d2
    imul eax,eax,10
    add eax,edx
    inc rbx
    jmp .d
.d2:
    mov [remote_status],eax
    mov rax,r13
    sub rax,r14                         ; body bytes
    mov rcx,rax
    mov rdi,r12
    lea rsi,[r12+r14]
    test rcx,rcx
    jz .done_move
    rep movsb
.done_move:
    mov [remote_body_len],rax
    mov byte [remote_body+rax],0
    mov eax,1
    jmp .ret
.fail:
    xor eax,eax
.ret:
    pop r15
    pop r14
    pop r13
    pop r12
    pop rbx
    ret

; ---------------------------------------------------------------------------
; remote_emit_answer(rdi = body ptr, rsi = body len) -> eax = 1 / 0
; Streams (or buffers, per the HREQ stream flag) the decoded assistant text.
; ---------------------------------------------------------------------------
remote_emit_answer:
    push rbx
    push r12
    push r13
    push r14
    push r15
    mov r12,rdi                         ; buf
    mov r13,rsi                         ; len
    lea r15,[r12+r13]                   ; JSON end bound
    cmp byte [remote_tls_protocol],1    ; anthropic?
    je .emit_anthropic
    ; ==== OpenAI path ====
    ; "content" (quoted-key match); require a non-empty string value, else reasoning_content
    lea rdx,[k_rm_key_content]
    mov r8d,K_RM_KEY_CONTENT_LEN
    call remote_find_key
    test rax,rax
    jz .reasoning
    cmp byte [rax],'"'
    jne .reasoning
    lea rcx,[rax+1]
    cmp rcx,r15
    jae .reasoning
    cmp byte [rcx],'"'                  ; empty "" -> try reasoning_content
    je .reasoning
    jmp .have_value
.reasoning:
    lea rdx,[k_rm_key_reasoning]
    mov r8d,K_RM_KEY_REASONING_LEN
    call remote_find_key
    test rax,rax
    jz .fail
    cmp byte [rax],'"'
    jne .fail
.have_value:
    mov rsi,rax
    lea rdi,[remote_answer]
    mov edx,RM_ANSWER_CAP
    call json_parse_string
    cmp rax,-1
    je .fail
    test rax,rax
    jz .fail
    mov r14,rax                         ; decoded byte length
    xor r13d,r13d                       ; offset
    mov r12,[remote_cur_req]
    mov r12,[r12+HREQ_STREAM_CB]        ; cb fn
    jmp .emit
    ; ==== Anthropic path ====
    ; Response: {"content":[{"type":"text","text":"..."}],...}
.emit_anthropic:
    ; Find "content" key
    lea rdx,[k_rm_key_content]
    mov r8d,K_RM_KEY_CONTENT_LEN
    call remote_find_key
    test rax,rax
    jz .fail
    ; rax points after ":" + ws of "content". Skip "[{"
    mov rsi,rax
    call json_skip_ws
    cmp byte [rsi],'['
    jne .fail
    inc rsi
    call json_skip_ws
    cmp byte [rsi],'{'
    jne .fail
    inc rsi
    ; Find "type":"text" within this object
    lea rdx,[k_rm_key_ant_type]
    mov r8d,K_RM_KEY_ANTYPE_LEN
    mov r12,rsi
    call remote_find_key
    test rax,rax
    jz .fail
    ; rax points after ":" + ws of "type". Value is "text"; skip it.
    ; Now find "text" key
    lea rdx,[k_rm_key_ant_text]
    mov r8d,K_RM_KEY_ANTEXT_LEN
    mov r12,rax
    call remote_find_key
    test rax,rax
    jz .fail
    ; rax points after ":" + ws of "text" -> the string value
    cmp byte [rax],'"'
    jne .fail
    mov rsi,rax
    lea rdi,[remote_answer]
    mov edx,RM_ANSWER_CAP
    call json_parse_string
    cmp rax,-1
    je .fail
    test rax,rax
    jz .fail
    mov r14,rax                         ; decoded byte length
    xor r13d,r13d                       ; offset
    mov r12,[remote_cur_req]
    mov r12,[r12+HREQ_STREAM_CB]        ; cb fn
.emit:
    cmp r13,r14
    jae .done
    lea rdi,[remote_answer]
    add rdi,r13
    mov rsi,r14
    sub rsi,r13
    mov edx,RM_EMIT_PIECE
    call utf8_fit_prefix
    test rax,rax
    jz .emit_raw
    mov ebx,eax
    jmp .emit_go
.emit_raw:
    mov ebx,1                           ; malformed lead byte: force progress
.emit_go:
    lea rdi,[remote_answer]
    add rdi,r13
    mov esi,ebx
    mov rdx,[remote_cur_req]
    mov rdx,[rdx+HREQ_CB_CTX]
    call r12
    test eax,eax
    jz .done
    add r13,rbx
    jmp .emit
.done:
    mov eax,1
    jmp .ret
.fail:
    xor eax,eax
.ret:
    pop r15
    pop r14
    pop r13
    pop r12
    pop rbx
    ret

; ---------------------------------------------------------------------------
; remote_find_key(rdx = key, r8d = key len; r12 = buf, r15 = buf end)
;   -> rax = value ptr (after ':' + ws), or 0 if not found.
; ---------------------------------------------------------------------------
remote_find_key:
    push rbx
    push rcx
    mov rbx,r12
.find:
    lea rax,[rbx+r8]
    cmp rax,r15
    ja .no
    mov ecx,r8d
    mov rdi,rbx
    mov rsi,rdx
    repe cmpsb
    je .hit
    inc rbx
    jmp .find
.hit:
    lea rsi,[rbx+r8]
    call json_skip_ws
    cmp rsi,r15
    jae .no
    cmp byte [rsi],':'
    je .colon
    inc rbx
    jmp .find
.colon:
    inc rsi
    call json_skip_ws
    cmp rsi,r15
    jae .no
    mov rax,rsi
    pop rcx
    pop rbx
    ret
.no:
    xor eax,eax
    pop rcx
    pop rbx
    ret

; ---------------------------------------------------------------------------
; remote_parse_usage: best-effort prompt/completion token counts.
; ---------------------------------------------------------------------------
remote_parse_usage:
    push rbx
    push r12
    push r15
    lea r12,[remote_body]
    mov rax,[remote_body_len]
    add rax,r12
    mov r15,rax                         ; end bound
    cmp byte [remote_tls_protocol],1    ; anthropic?
    je .usage_ant
    lea rdx,[k_rm_key_ptok]
    mov r8d,K_RM_KEY_PTOK_LEN
    call remote_find_key
    test rax,rax
    jz .no_ptok
    mov rsi,rax
    call json_parse_int
    cmp rax,-1
    je .no_ptok
    mov rbx,[remote_cur_stats]
    mov [rbx+HSTAT_PROMPT_TOKS],rax
.no_ptok:
    lea r12,[remote_body]
    mov rax,[remote_body_len]
    add rax,r12
    mov r15,rax
    lea rdx,[k_rm_key_ctok]
    mov r8d,K_RM_KEY_CTOK_LEN
    call remote_find_key
    test rax,rax
    jz .done
    mov rsi,rax
    call json_parse_int
    cmp rax,-1
    je .done
    mov rbx,[remote_cur_stats]
    mov [rbx+HSTAT_COMP_TOKS],rax
    jmp .done
.usage_ant:
    lea rdx,[k_rm_key_ant_itok]
    mov r8d,K_RM_KEY_ANITOK_LEN
    call remote_find_key
    test rax,rax
    jz .ant_no_ptok
    mov rsi,rax
    call json_parse_int
    cmp rax,-1
    je .ant_no_ptok
    mov rbx,[remote_cur_stats]
    mov [rbx+HSTAT_PROMPT_TOKS],rax
.ant_no_ptok:
    lea r12,[remote_body]
    mov rax,[remote_body_len]
    add rax,r12
    mov r15,rax
    lea rdx,[k_rm_key_ant_ctok]
    mov r8d,K_RM_KEY_ANCTOK_LEN
    call remote_find_key
    test rax,rax
    jz .done
    mov rsi,rax
    call json_parse_int
    cmp rax,-1
    je .done
    mov rbx,[remote_cur_stats]
    mov [rbx+HSTAT_COMP_TOKS],rax
.done:
    pop r15
    pop r12
    pop rbx
    ret

; ---------------------------------------------------------------------------
; remote_parse_finish: finish_reason "length" -> HSTAT_FINISH = 1, else 0.
; ---------------------------------------------------------------------------
remote_parse_finish:
    push rbx
    push r12
    push r15
    lea r12,[remote_body]
    mov rax,[remote_body_len]
    add rax,r12
    mov r15,rax
    cmp byte [remote_tls_protocol],1    ; anthropic?
    je .finish_ant
    lea rdx,[k_rm_key_finish]
    mov r8d,K_RM_KEY_FINISH_LEN
    call remote_find_key
    test rax,rax
    jz .len_default
    mov rdi,rax                         ; value ptr (after ws)
    lea rsi,[k_rm_finish_length]
    mov ecx,K_RM_FINISH_LEN
    repe cmpsb
    je .is_length
    jmp .len_default
.finish_ant:
    lea rdx,[k_rm_key_ant_sreason]
    mov r8d,K_RM_KEY_ANSREASON_LEN
    call remote_find_key
    test rax,rax
    jz .len_default
    mov rdi,rax
    lea rsi,[k_rm_finish_length]
    mov ecx,K_RM_FINISH_LEN
    repe cmpsb
    ; Anthropic stop_reason "end_turn" = stop (0), not "length" (1)
    ; Any stop_reason means the model finished normally -> 0
    jmp .len_default
.len_default:
    mov rbx,[remote_cur_stats]
    mov qword [rbx+HSTAT_FINISH],0
    jmp .ret
.is_length:
    mov rbx,[remote_cur_stats]
    mov qword [rbx+HSTAT_FINISH],1
.ret:
    pop r15
    pop r12
    pop rbx
    ret

%endif ; BMNET_REMOTE
