; ============================================================================
; net/chat_tui.inc - In-guest console chat TUI (Phase 4)
;
; ConOut-based (UEFI firmware text output) chat interface for the
; BMNET_REMOTE_TLS build. Reads keys via try_read_key_dual (PS/2 + serial +
; USB xHCI), sends messages through remote_post_tls (guest-side TLS to any
; provider), and prints responses inline. Works with the existing bmnet
; console glue (puts/nl/emit via ConOut).
;
; Layout (serial-terminal style):
;   Header lines
;   Blank line
;   Message history (each message printed as it arrives)
;   Blank line
;   Prompt "> " + input buffer (echoed via ConOut)
; ============================================================================

%ifndef CHAT_TUI_INC
%define CHAT_TUI_INC

%ifdef BMNET_REMOTE_TLS

; ----------------------------------------------------------------------------
; chat_tui_main() -> never returns (reboots on Esc/q)
;   Replaces serve() for the BMNET_REMOTE_TLS build.
; ----------------------------------------------------------------------------
chat_tui_main:
    push rbx
    push r12
    push r13
    push r14
    push r15

    ; ---- initialise TUI state ----
    xor eax,eax
    mov [chat_msg_count],rax
    mov [chat_scroll],rax
    mov [chat_inlen],rax
    mov byte [chat_inbuf],0

    ; ---- draw header ----
    call tui_draw_header

.tui_loop:
    ; ---- print prompt ----
    lea rdi,[k_tui_prompt]
    call puts
    ; ---- poll network (keep HTTP server alive) before blocking read ----
    call net_poll
    call tcpc_pump
    call tui_read_line
    cmp eax,-1
    je .tui_quit
    test rax,rax
    jz .tui_loop

    ; ---- command dispatch ----
    lea rsi,[chat_inbuf]
    lea rdi,[cmd_quit]
    mov ecx,cmd_quit_len
    call str_eq
    test eax,eax
    jnz .tui_quit
    lea rdi,[cmd_clear]
    mov ecx,cmd_clear_len
    call str_eq
    test eax,eax
    jnz .tui_clear

    ; ---- check upstream key is set ----
    mov rsi,remote_tls_upstream_key
    test byte [rsi],0
    jz .tui_nokey

    ; ---- store user message ----
    call tui_store_user_msg

    ; ---- send via remote_post_tls ----
    call tui_send_message
    test eax,eax
    jz .tui_send_fail

    ; ---- display assistant response ----
    call tui_display_answer
    jmp .tui_loop

.tui_send_fail:
    call tui_add_err_msg
    jmp .tui_loop

.tui_nokey:
    call tui_add_nokey_msg
    jmp .tui_loop

.tui_quit:
    pop r15
    pop r14
    pop r13
    pop r12
    pop rbx
    ret

.tui_clear:
    call clear_screen
    call tui_draw_header
    jmp .tui_loop

; ----------------------------------------------------------------------------
; str_eq(rsi = strA, rdi = strB, ecx = len) -> eax = 1 if first ecx bytes match
; ----------------------------------------------------------------------------
str_eq:
    push rsi
    push rdi
    push rcx
    push rax
    xor eax,eax
.str_lp:
    cmp rcx,0
    je .str_match
    lodsb
    mov dl,[rdi]
    inc rdi
    cmp al,dl
    jne .str_nomatch
    dec rcx
    jmp .str_lp
.str_match:
    mov eax,1
    jmp .str_done
.str_nomatch:
    xor eax,eax
.str_done:
    pop rax
    pop rcx
    pop rdi
    pop rsi
    ret

; ----------------------------------------------------------------------------
; clear_screen() - clear the ConOut screen via UEFI firmware
; ----------------------------------------------------------------------------
clear_screen:
    push rdi
    push rax
    mov rdi,[con_out]
    mov rax,[rdi+CON_OUT_CLEAR_SCREEN]
    call efi_call
    pop rax
    pop rdi
    ret

; ----------------------------------------------------------------------------
; tui_draw_header() - draw title and status
; ----------------------------------------------------------------------------
tui_draw_header:
    push rdi
    push rsi
    lea rdi,[k_tui_title]
    call puts
    call nl
    ; Status
    mov rsi,remote_tls_upstream_key
    test byte [rsi],0
    jnz .hdr_conn
    lea rdi,[k_tui_status_nokey]
    jmp .hdr_status
.hdr_conn:
    lea rdi,[k_tui_status_conn]
.hdr_status:
    call puts
    call nl
    call nl                      ; blank line before messages
    pop rsi
    pop rdi
    ret

; ----------------------------------------------------------------------------
; tui_read_line() -> rax = length in chat_inbuf (NUL-terminated), or -1 for quit
;   Reads keys via ConIn->ReadKey (non-blocking), echoes via emit.
;   Caller polls net_poll between calls.
; ----------------------------------------------------------------------------
tui_read_line:
    push rbx
    push r12
    xor ebx,ebx                   ; input length
    mov byte [chat_inbuf],0
.rl_poll:
    ; Poll network (keep HTTP server alive)
    call net_poll
    call tcpc_pump
    ; Poll ConIn for a key (non-blocking)
    mov rdi,[con_in]
    lea rsi,[key_buf]
    mov rax,[rdi+CON_IN_READ_KEY]
    call efi_call
    test rax,rax
    jnz .rl_poll                  ; EFI_NOT_READY: no key waiting
    ; key_buf[2..3] = Unicode character
    movzx eax,word [key_buf+2]
    test eax,eax
    jz .rl_poll                   ; scan code only (no Unicode)

    ; Esc or q: quit (only when nothing typed yet; otherwise treat as text)
    cmp ebx,0
    jne .rl_printable
    cmp al,27
    je .rl_quit
    cmp al,'q'
    je .rl_quit
    cmp al,'Q'
    je .rl_quit
    jmp .rl_printable

    ; Enter
    cmp al,13
    je .rl_enter
    cmp al,10
    je .rl_enter

    ; Backspace / Delete
    cmp al,8
    je .rl_bs
    cmp al,127
    je .rl_bs

    ; Printable character
.rl_printable:
    cmp al,32
    jb .rl_poll
    cmp al,126
    ja .rl_poll
    mov ebx,[chat_inlen]
    cmp ebx,240
    jae .rl_poll
    mov [chat_inbuf+ebx],al
    inc ebx
    mov byte [chat_inbuf+ebx],0
    call emit                     ; echo
    jmp .rl_poll

.rl_bs:
    mov ebx,[chat_inlen]
    test ebx,ebx
    jz .rl_poll
    dec ebx
    mov byte [chat_inbuf+ebx],0
    mov al,8
    call emit
    mov al,' '
    call emit
    mov al,8
    call emit
    jmp .rl_poll

.rl_enter:
    call nl                       ; newline after input
    mov rax,rbx                   ; return length
    pop r12
    pop rbx
    ret

.rl_quit:
    mov eax,-1
    pop r12
    pop rbx
    ret

; ----------------------------------------------------------------------------
; tui_send_message() - build JSON body and call remote_post_tls
;   Returns eax=1 on success, 0 on failure.
; ----------------------------------------------------------------------------
tui_send_message:
    push rbx
    push r12
    push r13
    push r14
    push r15

    lea rdi,[remote_req]
    lea r14,[rdi+RM_REQ_CAP-1]

    cmp byte [remote_tls_protocol],1
    je .tsm_ant

    ; ---- OpenAI JSON ----
    lea rsi,[k_rm_req_open]
    call http_buf_puts
    lea rsi,[REMOTE_MODEL]
    call http_buf_puts
    lea rsi,[k_rm_req_mid1]
    call http_buf_puts
    mov rax,512
    call http_buf_u64
    lea rsi,[k_rm_req_mid2]
    call http_buf_puts
    lea rsi,[k_rm_msg_open]
    call http_buf_puts
    lea rsi,[k_rm_role_user]
    call http_buf_puts
    lea rsi,[k_rm_content_open]
    call http_buf_puts
    mov rsi,chat_inbuf
    mov rdx,[chat_inlen]
    call json_escape_append
    lea rsi,[k_rm_msg_close]
    call http_buf_puts
    lea rsi,[k_rm_req_close]
    call http_buf_puts
    jmp .tsm_done

.tsm_ant:
    lea rsi,[k_ant_req_open]
    call http_buf_puts
    lea rsi,[k_ant_model]
    call http_buf_puts
    lea rsi,[k_ant_mid1]
    call http_buf_puts
    mov rax,512
    call http_buf_u64
    lea rsi,[k_ant_mid2]
    call http_buf_puts
    lea rsi,[k_ant_msg_open]
    call http_buf_puts
    lea rsi,[k_ant_role_user]
    call http_buf_puts
    lea rsi,[k_ant_content_open]
    call http_buf_puts
    mov rsi,chat_inbuf
    mov rdx,[chat_inlen]
    call json_escape_append
    lea rsi,[k_ant_msg_close]
    call http_buf_puts

.tsm_done:
    lea rax,[remote_req]
    sub rdi,rax
    mov r13d,edi
    lea rdi,[remote_req]
    mov esi,r13d
    call remote_post_tls
    test eax,eax
    jz .tsm_fail
    mov eax,1
    jmp .tsm_ret
.tsm_fail:
    xor eax,eax
.tsm_ret:
    pop r15
    pop r14
    pop r13
    pop r12
    pop rbx
    ret

; ----------------------------------------------------------------------------
; tui_display_answer() - parse remote_body, store + print assistant response
; ----------------------------------------------------------------------------
tui_display_answer:
    push rbx
    push r12
    push r13
    push r14
    push r15

    mov ebx,[chat_msg_count]
    cmp ebx,32
    jae .td_full
    mov byte [chat_msg_role+ebx],1   ; assistant

    cmp byte [remote_tls_protocol],1
    je .td_ant

    ; ---- OpenAI: find "content" key ----
    lea rdx,[k_rm_key_content]
    mov r8d,K_RM_KEY_CONTENT_LEN
    mov r12,remote_body
    mov rax,[remote_body_len]
    add rax,r12
    mov r15,rax
    call remote_find_key
    test rax,rax
    jz .td_fail
    cmp byte [rax],'"'
    jne .td_fail
    mov rsi,rax
    lea rdi,[remote_answer]
    mov edx,RM_ANSWER_CAP
    call json_parse_string
    cmp rax,-1
    je .td_fail
    test rax,rax
    jz .td_fail
    ; Print role prefix
    lea rdi,[k_tui_asst]
    call puts
    ; Print answer text
    mov byte [remote_answer+rax],0   ; NUL-terminate
    lea rdi,[remote_answer]
    call puts
    call nl
    ; Store message
    mov rdx,rax
    lea rsi,[remote_answer]
    call tui_store_str
    inc dword [chat_msg_count]
    jmp .td_ret

.td_ant:
    ; ---- Anthropic: find "content" -> [{"type":"text","text":"..."}] ----
    lea rdx,[k_rm_key_content]
    mov r8d,K_RM_KEY_CONTENT_LEN
    mov r12,remote_body
    mov rax,[remote_body_len]
    add rax,r12
    mov r15,rax
    call remote_find_key
    test rax,rax
    jz .td_fail
    ; Skip "[{"
    mov rsi,rax
    call json_skip_ws
    cmp byte [rsi],'['
    jne .td_fail
    inc rsi
    call json_skip_ws
    cmp byte [rsi],'{'
    jne .td_fail
    inc rsi
    mov r12,rsi
    lea rdx,[k_rm_key_ant_type]
    mov r8d,K_RM_KEY_ANTYPE_LEN
    call remote_find_key
    test rax,rax
    jz .td_fail
    ; Find "text" key
    mov r12,rax
    lea rdx,[k_rm_key_ant_text]
    mov r8d,K_RM_KEY_ANTEXT_LEN
    call remote_find_key
    test rax,rax
    jz .td_fail
    cmp byte [rax],'"'
    jne .td_fail
    mov rsi,rax
    lea rdi,[remote_answer]
    mov edx,RM_ANSWER_CAP
    call json_parse_string
    cmp rax,-1
    je .td_fail
    test rax,rax
    jz .td_fail
    lea rdi,[k_tui_asst]
    call puts
    mov byte [remote_answer+rax],0   ; NUL-terminate
    lea rdi,[remote_answer]
    call puts
    call nl
    mov rdx,rax
    lea rsi,[remote_answer]
    call tui_store_str
    inc dword [chat_msg_count]
    jmp .td_ret

.td_fail:
    lea rdi,[k_tui_err_send]
    call puts
    call nl
.td_ret:
    pop r15
    pop r14
    pop r13
    pop r12
    pop rbx
    ret

.td_full:
    pop r15
    pop r14
    pop r13
    pop r12
    pop rbx
    ret

; ----------------------------------------------------------------------------
; tui_add_err_msg() / tui_add_nokey_msg() - print error messages
; ----------------------------------------------------------------------------
tui_add_err_msg:
    lea rdi,[k_tui_err_send]
    call puts
    call nl
    ret

tui_add_nokey_msg:
    lea rdi,[k_tui_err_nokey]
    call puts
    call nl
    ret

; ----------------------------------------------------------------------------
; tui_store_user_msg() - store chat_inbuf as user message
; ----------------------------------------------------------------------------
tui_store_user_msg:
    push rbx
    push r12
    push rcx
    push rdi
    mov ebx,[chat_msg_count]
    cmp ebx,32
    jae .tsum_full
    mov byte [chat_msg_role+ebx],0   ; user
    mov rsi,chat_inbuf
    mov rdx,[chat_inlen]
    call tui_store_str
    inc dword [chat_msg_count]
.tsum_full:
    pop rdi
    pop rcx
    pop r12
    pop rbx
    ret

; ----------------------------------------------------------------------------
; tui_store_str(rsi = text ptr, rdx = length) - store as assistant msg at index ebx
; ----------------------------------------------------------------------------
tui_store_str:
    push rbx
    push r12
    push rcx
    push rdi
    mov r12,rsi                      ; text ptr
    mov rcx,rdx                      ; length
    ; Compute offset: sum of previous message lengths
    xor r13d,r13d                    ; offset
    xor eax,eax
.str_sum:
    cmp eax,[chat_msg_count]
    je .str_sum_done
    add r13d,[chat_msg_len+rax*4]
    inc eax
    jmp .str_sum
.str_sum_done:
    mov rdi,chat_msg_text
    add rdi,r13                      ; dest
    rep movsb                        ; copy rcx bytes
    mov [chat_msg_off+rbx*4],r13d
    mov [chat_msg_len+rbx*4],ecx
    pop rdi
    pop rcx
    pop r12
    pop rbx
    ret

; ============================================================================
; Data
; ============================================================================

k_provider_openai:   db 'OpenAI-compatible',0
k_provider_anthropic:db 'Anthropic',0

; Anthropic JSON request parts
k_ant_req_open:  db '{"model":"',0
k_ant_model:     db 'claude-3-haiku',0
k_ant_mid1:      db '","max_tokens":',0
k_ant_mid2:      db ',"messages":[',0
k_ant_msg_open:  db '{"role":"',0
k_ant_role_user: db 'user',0
k_ant_content_open: db '","content":"',0
k_ant_msg_close: db '"}]}',0

; TUI commands
cmd_quit:     db 'quit',0
cmd_quit_len: equ $-cmd_quit
cmd_clear:    db 'clear',0
cmd_clear_len:equ $-cmd_clear

%endif  ; BMNET_REMOTE_TLS
%endif  ; CHAT_TUI_INC
