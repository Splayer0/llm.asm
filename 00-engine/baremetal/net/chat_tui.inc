; ============================================================================
; net/chat_tui.inc - In-guest console chat TUI (Phase 4)
;
; Plain text ConOut chat interface. Simple header, status line, message
; history, and input prompt. Backspace supported via UEFI scan code 0x0E.
; No borders or colors — guaranteed to render on any UEFI ConOut.
; ============================================================================

%ifndef CHAT_TUI_INC
%define CHAT_TUI_INC

%ifdef BMNET_REMOTE_TLS

; ---- UEFI scan codes ----
%define SCAN_ESC    0x17
%define SCAN_BACK   0x0E    ; backspace
%define SCAN_DELETE 0x93
%define SCAN_UP     0x81
%define SCAN_DOWN   0x82
%define SCAN_LEFT   0x83
%define SCAN_RIGHT  0x84
%define SCAN_HOME   0x97
%define SCAN_END    0x99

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
; chat_tui_main() - main TUI loop, never returns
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

    call clear_screen
    call tui_draw_header
    call draw_input_line

.tui_loop:
    ; ---- poll network (keep HTTP server alive) ----
    call net_poll
    call tcpc_pump

    ; ---- read key ----
    call tui_read_key
    test eax,eax
    jz .tui_loop

    cmp eax,-1
    je .tui_quit

    call tui_handle_key
    jmp .tui_loop

.tui_quit:
    call clear_screen
    pop r15
    pop r14
    pop r13
    pop r12
    pop rbx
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
; tui_redraw() - redraw entire screen (simple: clear + header + messages)
; ----------------------------------------------------------------------------
tui_redraw:
    call clear_screen
    call tui_draw_header
    call draw_messages
    call draw_input_line
    ret

; ----------------------------------------------------------------------------
; draw_messages() - draw visible message history
; ----------------------------------------------------------------------------
draw_messages:
    push rdi
    push rsi
    push rax
    push rcx

    mov ecx,[chat_msg_count]
    cmp ecx,0
    je .draw_done

    xor ebx,ebx               ; row counter
    mov esi,[chat_scroll]     ; message index to start from
.draw_msg_loop:
    cmp esi,[chat_msg_count]
    je .draw_done
    cmp ebx,20                ; max rows
    je .draw_done

    movzx eax,byte [chat_msg_role+esi]
    test eax,eax
    jnz .msg_asst
    lea rsi,[k_tui_prefix_user]
    jmp .pfx_done
.msg_asst:
    lea rsi,[k_tui_prefix_asst]
.pfx_done:
    call puts

    mov eax,[chat_msg_off+esi*4]
    mov edx,[chat_msg_len+esi*4]
    add rax,chat_msg_text
    mov rsi,rax
    call puts
    call nl

    inc ebx
    inc esi
    jmp .draw_msg_loop
.draw_done:
    pop rcx
    pop rax
    pop rsi
    pop rdi
    ret

; ----------------------------------------------------------------------------
; draw_input_line() - draw input prompt + buffer at bottom
; ----------------------------------------------------------------------------
draw_input_line:
    push rdi
    push rsi

    lea rdi,[k_tui_prompt]
    call puts
    mov rsi,chat_inbuf
    call puts
    call nl

    pop rsi
    pop rdi
    ret

; ----------------------------------------------------------------------------
; tui_read_key() -> rax = key code or Unicode, or 0 if none
;   Blocks until a key is pressed using BS->WaitForEvent on ConIn->WaitForKey.
; ----------------------------------------------------------------------------
tui_read_key:
    push rbx
    push rsi
    push rdx
    push rcx
    push r8
    push r9
    push rax

    call net_poll
    call tcpc_pump

    ; Wait for a key to be available (blocking)
    ; efi_call remaps: RDI->RCX(1st), RSI->RDX(2nd), RDX->R8(3rd), RCX->R9(4th)
    mov rdi,[con_in]
    mov rsi,[rdi+16]      ; rsi = WaitForKey event (2nd arg)
    mov rdx,[bs]          ; rdx = boot services table
    mov rbx,[rdx+96]      ; rbx = WaitForEvent function pointer
    mov rdi,1             ; NumberOfEvents = 1 (1st arg)
    sub rsp,8             ; stack space for Index output
    mov rdx,rsp           ; Index pointer (3rd arg)
    mov rax,rbx           ; rax = function pointer for efi_call
    call efi_call
    add rsp,8

    ; Read the key
    mov rdi,[con_in]       ; save con_in
    mov rax,[rdi+CON_IN_READ_KEY]  ; RAX = ReadKey function pointer
    mov rdi,key_buf         ; RDI = key_buf address (1st arg → RCX via efi_call)
    xor rsi,rsi             ; no 2nd arg
    xor rdx,rdx             ; no 3rd arg
    call efi_call
    test rax,rax
    jnz .rk_none

    ; key_buf[0..1] = scan code, key_buf[2..3] = Unicode
    movzx eax,word [key_buf]       ; scan code
    movzx edx,word [key_buf+2]     ; Unicode

    test edx,edx
    jnz .rk_unicode                ; has Unicode char

    ; scan code only
    cmp eax,SCAN_ESC
    je .rk_esc
    cmp eax,SCAN_BACK
    je .rk_bs
    cmp eax,SCAN_DELETE
    je .rk_delete
    cmp eax,SCAN_UP
    je .rk_up
    cmp eax,SCAN_DOWN
    je .rk_down
    cmp eax,SCAN_LEFT
    je .rk_left
    cmp eax,SCAN_RIGHT
    je .rk_right
    cmp eax,SCAN_HOME
    je .rk_home
    cmp eax,SCAN_END
    je .rk_end
    jmp .rk_none

.rk_unicode:
    test eax,eax
    jnz .rk_none                   ; scan code + Unicode, ignore
    mov eax,edx
    jmp .rk_done

.rk_esc:   mov eax,-1;  jmp .rk_done
.rk_bs:    mov eax,8;   jmp .rk_done      ; backspace
.rk_delete:mov eax,127; jmp .rk_done      ; delete
.rk_up:    mov eax,SCAN_UP;    jmp .rk_done
.rk_down:  mov eax,SCAN_DOWN;  jmp .rk_done
.rk_left:  mov eax,SCAN_LEFT;  jmp .rk_done
.rk_right: mov eax,SCAN_RIGHT; jmp .rk_done
.rk_home:  mov eax,SCAN_HOME;  jmp .rk_done
.rk_end:   mov eax,SCAN_END;   jmp .rk_done

.rk_none:
    pop rax
    pop r9
    pop r8
    pop rcx
    pop rdx
    pop rsi
    pop rbx
    xor eax,eax
    ret

.rk_done:
    pop rax
    pop r9
    pop r8
    pop rcx
    pop rdx
    pop rsi
    pop rbx
    ret

; ----------------------------------------------------------------------------
; tui_handle_key() - process a key press
; ----------------------------------------------------------------------------
tui_handle_key:
    push rcx

    cmp eax,SCAN_UP
    je .th_up
    cmp eax,SCAN_DOWN
    je .th_down
    cmp eax,SCAN_LEFT
    je .th_left
    cmp eax,SCAN_RIGHT
    je .th_right
    cmp eax,SCAN_HOME
    je .th_home
    cmp eax,SCAN_END
    je .th_end
.th_up:
    call tui_cursor_up
    jmp .th_done
.th_down:
    call tui_cursor_down
    jmp .th_done
.th_left:
    call tui_cursor_left
    jmp .th_done
.th_right:
    call tui_cursor_right
    jmp .th_done
.th_home:
    call tui_cursor_home
    jmp .th_done
.th_end:
    call tui_cursor_end
    jmp .th_done
    cmp eax,13
    je .th_enter
    cmp eax,8
    je .th_bs
    cmp eax,127
    je .th_delete
    cmp eax,27
    je .th_quit
    cmp eax,'q'
    je .th_quit
    cmp eax,'Q'
    je .th_quit
    cmp eax,32
    jb .th_done
    cmp eax,126
    ja .th_done
    jmp .th_printable

.th_enter:
    call tui_submit_message
    jmp .th_done

.th_bs:
    call tui_backspace
    jmp .th_done

.th_delete:
    call tui_delete_key
    jmp .th_done

.th_printable:
    call tui_insert_char
    jmp .th_done

.th_quit:
    mov eax,-1
    jmp .th_done

.th_done:
    pop rcx
    ret

; ----------------------------------------------------------------------------
; tui_insert_char() - append char to input buffer
; ----------------------------------------------------------------------------
tui_insert_char:
    push rbx

    mov ebx,[chat_inlen]
    cmp ebx,240
    jae .tic_done

    mov al,[tmp_insert_char]
    mov [chat_inbuf+ebx],al
    inc dword [chat_inlen]
    mov byte [chat_inbuf+ebx+1],0
    call emit

.tic_done:
    pop rbx
    ret

; ----------------------------------------------------------------------------
; tui_backspace() - delete char before cursor
; ----------------------------------------------------------------------------
tui_backspace:
    push rbx

    mov ebx,[chat_inlen]
    test ebx,ebx
    jz .tbs_done
    dec ebx
    mov [chat_inlen],ebx
    mov byte [chat_inbuf+ebx],0
    mov al,8
    call emit
    mov al,' '
    call emit
    mov al,8
    call emit
.tbs_done:
    pop rbx
    ret

; ----------------------------------------------------------------------------
; tui_delete_key() - delete char at cursor (same as backspace for now)
; ----------------------------------------------------------------------------
tui_delete_key:
    push rbx

    mov ebx,[chat_inlen]
    test ebx,ebx
    jz .tud_done
    dec ebx
    mov [chat_inlen],ebx
    mov byte [chat_inbuf+ebx],0
.tud_done:
    pop rbx
    ret

; ----------------------------------------------------------------------------
; Cursor movement (no-op for now - single line input)
; ----------------------------------------------------------------------------
tui_cursor_up:     ret
tui_cursor_down:   ret
tui_cursor_left:   ret
tui_cursor_right:  ret
tui_cursor_home:   ret
tui_cursor_end:    ret

; ----------------------------------------------------------------------------
; tui_submit_message() - send current input as a message
; ----------------------------------------------------------------------------
tui_submit_message:
    push rbx

    mov eax,[chat_inlen]
    test eax,eax
    jz .tsm_done

    mov rsi,remote_tls_upstream_key
    test byte [rsi],0
    jz .tsm_nokey

    call tui_store_user_msg
    call tui_send_message
    test eax,eax
    jz .tsm_send_fail

    call tui_display_answer

    xor eax,eax
    mov [chat_inlen],eax
    mov byte [chat_inbuf],0
    call tui_redraw
    jmp .tsm_done

.tsm_send_fail:
    call tui_add_err_msg
    jmp .tsm_done

.tsm_nokey:
    call tui_add_nokey_msg
.tsm_done:
    pop rbx
    ret

; ----------------------------------------------------------------------------
; tui_store_user_msg() - store chat_inbuf as user message
; ----------------------------------------------------------------------------
tui_store_user_msg:
    push rbx

    mov ebx,[chat_msg_count]
    cmp ebx,32
    jae .tsum_full
    mov byte [chat_msg_role+ebx],0   ; user
    mov rsi,chat_inbuf
    mov rdx,[chat_inlen]
    call tui_store_str
    inc dword [chat_msg_count]
.tsum_full:
    pop rbx
    ret

; ----------------------------------------------------------------------------
; tui_store_str(rsi = text ptr, rdx = length) - store msg at index ebx
; ----------------------------------------------------------------------------
tui_store_str:
    push rbx
    push r12
    push rcx
    push rdi

    mov r12,rsi
    mov rcx,rdx
    cmp rcx,240
    mov rcx,240
    cmova rcx,rdx

    xor r13d,r13d
    xor eax,eax
.tss_sum:
    cmp eax,[chat_msg_count]
    je .tss_sum_done
    add r13d,[chat_msg_len+rax*4]
    inc eax
    jmp .tss_sum
.tss_sum_done:

    add r13d,ecx
    cmp r13d,4096
    ja .tss_full

    mov rdi,chat_msg_text
    add rdi,r13
    rep movsb
    mov [chat_msg_off+rbx*4],r13d
    mov [chat_msg_len+rbx*4],ecx

.tss_full:
    pop rdi
    pop rcx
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
    lea rdi,[k_tui_prefix_asst]
    call puts
    mov byte [remote_answer+rax],0
    lea rdi,[remote_answer]
    call puts
    call nl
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
    lea rdi,[k_tui_prefix_asst]
    call puts
    mov byte [remote_answer+rax],0
    lea rdi,[remote_answer]
    call puts
    call nl
    mov rdx,rax
    lea rsi,[remote_answer]
    call tui_store_str
    inc dword [chat_msg_count]
    jmp .td_ret

.td_fail:
    call tui_add_err_msg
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
; tui_add_err_msg() / tui_add_nokey_msg()
; ----------------------------------------------------------------------------
tui_add_err_msg:
    push rdi
    lea rdi,[k_tui_err_send]
    call puts
    call nl
    pop rdi
    ret

tui_add_nokey_msg:
    push rdi
    lea rdi,[k_tui_err_nokey]
    call puts
    call nl
    pop rdi
    ret

; ----------------------------------------------------------------------------
; tui_send_message() - build JSON body and call remote_post_tls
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
    ; ---- Anthropic JSON ----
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

; ============================================================================
; Data
; ============================================================================

k_tui_title:          db 'llm.asm :: Bare-Metal Chat TUI',0

k_tui_status_conn:    db 'Protocol: OpenAI    Key: set',0
k_tui_status_nokey:   db 'Protocol: OpenAI    Key: not set (POST /v1/upstream)',0

k_tui_prefix_user:    db '> user: ',0
k_tui_prefix_asst:    db '  assistant: ',0

k_tui_prompt:         db '> ',0

k_tui_err_send:       db '[send failed]',0
k_tui_err_nokey:      db '[no upstream key set - POST /v1/upstream]',0

k_ant_req_open:  db '{"model":"',0
k_ant_model:     db 'claude-3-haiku',0
k_ant_mid1:      db '","max_tokens":',0
k_ant_mid2:      db ',"messages":[',0
k_ant_msg_open:  db '{"role":"',0
k_ant_role_user: db 'user',0
k_ant_content_open: db '","content":"',0
k_ant_msg_close: db '"}]}',0

cmd_quit:     db 'quit',0
cmd_quit_len: equ $-cmd_quit
cmd_clear:    db 'clear',0
cmd_clear_len:equ $-cmd_clear

%endif  ; BMNET_REMOTE_TLS
%endif  ; CHAT_TUI_INC