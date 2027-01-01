; ============================================================================
; net/remote_tls_inc.inc - direct HTTPS (mbedTLS 3.6.8) transport for
; BMNET_REMOTE_TLS builds (defined together with BMNET_REMOTE).
;
; The relocatable mbedTLS blob (build/remote-tls/mbedtls.bin, link base
; 0x400000) is incbin'd into the image, relocated on first HTTPS request into
; UEFI loader-owned pages below 2 GB, and entered via its vtable:
;     tls_client_run(&plat) -> tls_client_api_t*   (magic "TLS1")
; mbedTLS's BIO calls back into tls_io_send/tls_io_recv (SysV ABI), which speak
; the bare-metal TCP client to REMOTE_TLS_SRV_IP:REMOTE_TLS_SRV_PORT.
;
; Handshake and record I/O are synchronous under RM_DEADLINE_MS (default
; 90 s); the UEFI watchdog is re-armed on every pump iteration. io_recv
; returns: bytes (>0), 0 (clean peer close / EOF) or -9 (deadline). mbedTLS
; loops internally on WANT_READ/WANT_WRITE.
;
; The upstream API key is entered at runtime (POST /v1/upstream, RAM only).
; It is never baked into the image or committed. remote_engine picks
; remote_post_tls when BMNET_REMOTE_TLS is defined.
; ============================================================================

%ifdef BMNET_REMOTE_TLS


%ifndef RM_DEADLINE_MS
%define RM_DEADLINE_MS 90000
%endif

%define TLS_ERR_IO      -9
%define TLS_API_MAGIC   0x31534C54     ; "TLS1"
%define TLS_API_VERSION 1

; tls_client_api_t offsets (magic u32 @0, version u32 @4)
%define TLS_API_INIT        8
%define TLS_API_OPEN        16
%define TLS_API_WRITE       24
%define TLS_API_READ        32
%define TLS_API_CLOSE       40
%define TLS_API_LASTERR     48
%define TLS_API_LASTALERT   56

; tls_client_platform_t offsets
%define TLS_PLAT_RT     0
%define TLS_PLAT_TIMECB 8
%define TLS_PLAT_IOSEND 16
%define TLS_PLAT_IORECV 24
%define TLS_PLAT_IOCTX  32
%define TLS_PLAT_SIZE   40

; BMTLS001 blob header offsets
%define TLSB_FILE_BYTES 8
%define TLSB_MEM_B      16
%define TLSB_ENTRY      24
%define TLSB_NRELOC     32
%define TLSB_LINK_BASE  40
%define TLSB_HDR_SZ     64
%define RM_TLS_RX_CAP   65536

; mbedTLS blob (relocatable flat image)

; ============================================================================
; remote_tls_blob_load -> rax = vtable ptr (0 on failure). Idempotent.
; Allocates below 2 GB (AllocateMaxAddress: highest fitting range).
; ============================================================================
remote_tls_blob_load:
    push rbx
    push r12
    push r13
    push r14
    push r15
    cmp byte [remote_tls_loaded],1
    je .loaded
    ; AllocatePages(AllocateMaxAddress=1, MemoryType=EfiLoaderData=2):
    ; *Memory needs the highest allowed address -> pass 0x7fffffff (<2 GB)
    mov dword [remote_tls_scratch], 0x7fffffff
    mov rdi,1                            ; AllocateMaxAddress (highest fit)
    mov esi,2                            ; EFI_LOADER_DATA
    mov rdx,[remote_tls_blob+TLSB_MEM_B]
    add rdx,0xfff
    shr rdx,12                           ; pages
    lea rcx,[remote_tls_scratch]         ; &*Memory: highest allowed address
    mov rax,[bs]
    mov rax,[rax+BS_ALLOCATE_PAGES]
    call efi_call
    test rax,rax
    jns .alloc_ok
    xor eax,eax
    jmp .fail
.alloc_ok:
    mov ebx,[remote_tls_scratch]         ; *Memory -> allocated base (<2 GB)
    mov [remote_tls_base],rbx
    mov rdi,rbx
    xor eax,eax
    mov rcx,[remote_tls_blob+TLSB_MEM_B]
    rep stosb
    mov rdi,rbx
    lea rsi,[remote_tls_blob+TLSB_HDR_SZ]
    mov rcx,[remote_tls_blob+TLSB_FILE_BYTES]
    rep movsb
    mov r12,rbx
    sub r12,[remote_tls_blob+TLSB_LINK_BASE]  ; delta
    lea rsi,[remote_tls_blob+TLSB_HDR_SZ]
    add rsi,[remote_tls_blob+TLSB_FILE_BYTES]
    mov rcx,[remote_tls_blob+TLSB_NRELOC]
.fix:
    test rcx,rcx
    jz .fixed
    mov rax,[rsi]
    cmp qword [rsi+8],4
    je .fix32
    add [rbx+rax],r12
    jmp .next
.fix32:
    add [rbx+rax],r12d
.next:
    add rsi,16
    dec rcx
    jmp .fix
.fixed:
    mov rax,[sys_table]
    mov rax,[rax+ST_RUNTIME_SERVICES]
    mov [remote_tls_plat+TLS_PLAT_RT],rax
    mov qword [remote_tls_plat+TLS_PLAT_TIMECB],0
    lea rax,[tls_io_send]
    mov [remote_tls_plat+TLS_PLAT_IOSEND],rax
    lea rax,[tls_io_recv]
    mov [remote_tls_plat+TLS_PLAT_IORECV],rax
    mov qword [remote_tls_plat+TLS_PLAT_IOCTX],0
    mov rax,rbx                          ; load base
    add rax,[remote_tls_blob+TLSB_ENTRY]
    lea rdi,[remote_tls_plat]
    call rax
    test rax,rax
    jz .fail
    mov [remote_tls_api],rax
    mov byte [remote_tls_loaded],1
.loaded:
    mov rax,[remote_tls_api]
    jmp .done
.fail:
    xor eax,eax
.done:
    pop r15
    pop r14
    pop r13
    pop r12
    pop rbx
    ret

; ============================================================================
; remote_tls_init: boot-time lazy load (idempotent). rax = 1 ok / 0 fail.
; Failure is non-fatal at boot (remote chat needs it, mock does not).
; ============================================================================
remote_tls_init:
    ; The PE loader is not guaranteed to zero the uninitialized tail of the
    ; .data section (BSS). Everything below is read before first write, so
    ; zero the whole TLS BSS span ourselves (it is contiguous).
    lea rdi,[remote_tls_rx]
    lea rcx,[remote_tls_buf]
    add rcx,16384
    sub rcx,rdi
    xor eax,eax
    rep stosb
    cmp byte [remote_tls_loaded],1
    je .ok
    call remote_tls_blob_load
    test rax,rax
    jz .fail
.ok:
    mov eax,1
    ret
.fail:
    xor eax,eax
    ret

; ============================================================================
; tls_io_send(ctx, buf, len) -> bytes written (>0) or 0 on failure
; SysV ABI. Sends via the tcpc client, MSS 1460, ACK-synchronous.
; ============================================================================
tls_io_send:
    push rbx
    push r12
    push r13
    push r14
    mov r12,rsi                          ; buf
    mov r13,rdx                          ; len
    xor ebx,ebx                          ; total written
.loop:
    test r13,r13
    jz .done
    mov r14,1460
    cmp r13,r14
    cmovb r14,r13
    mov rdi,r12
    mov esi,r14d
    call tcpc_send                      ; eax = 1 ok / 0 fail (boolean, NOT a byte count)
    test eax,eax
    jz .done
    add r12,r14                         ; tcpc_send consumes the whole segment
    add ebx,r14d
    sub r13,r14
    jmp .loop
.done:
    mov eax,ebx
    pop r14
    pop r13
    pop r12
    pop rbx
    ret

; ============================================================================
; tls_io_recv(ctx, buf, len) -> bytes (>0), 0 (EOF) or -9 (deadline)
; Blocks with pump until ciphertext is available or the deadline hits.
; tcpc state PEER_FIN with no staged bytes = clean EOF.
; ============================================================================
tls_io_recv:
    push rbx
    push r12
    push r13
    push r14
    push r15
    mov r12,rsi                          ; buf
    mov r13d,edx                         ; len
.pump:
    mov rax,[remote_tls_rx_off]
    mov rcx,[remote_tls_rx_read]
    sub rax,rcx                          ; available
    test rax,rax
    jz .no_staged
    cmp rax,r13
    cmova rax,r13
    mov rdi,r12
    lea rsi,[remote_tls_rx]       ; RIP-rel base, then add index (no RIP+index encoding!)
    add rsi,rcx
    mov ecx,eax
    rep movsb
    add [remote_tls_rx_read],rax
    jmp .ret
.no_staged:
    cmp byte [tcpc_state],TCPC_PEER_FIN
    je .eof
    call net_now_ms
    cmp rax,[remote_tls_deadline]
    jae .timeout
    mov edi,WD_RUN_S
    mov esi,WD_CODE_RUN
    call watchdog                       ; re-arm 60 s watchdog
    call tcpc_pump                      ; drain one RX batch
    mov rdi,1000                        ; 1 ms stall
    mov rax,[bs]
    mov rax,[rax+248]                   ; EFI_BOOT_SERVICES.Stall @ 248
    call efi_call
    jmp .pump
.eof:
    xor eax,eax
    jmp .ret
.timeout:
    mov eax,TLS_ERR_IO
.ret:
    pop r15
    pop r14
    pop r13
    pop r12
    pop rbx
    ret

; ============================================================================
; TCP client callbacks staging ciphertext for mbedTLS (linear buffer)
; ============================================================================
remote_tls_consume:                      ; rdi=data, esi=len -> eax=1/0
    push rbx
    push r12
    mov r12,rdi
    mov ebx,esi
    mov rax,[remote_tls_rx_off]
    lea rcx,[rax+rbx]
    cmp rcx,RM_TLS_RX_CAP
    ja .no
    lea rdi,[remote_tls_rx]
    add rdi,rax
    mov rsi,r12
    mov ecx,ebx
    rep movsb
    add [remote_tls_rx_off],rbx
    mov eax,1
    pop r12
    pop rbx
    ret
.no:
    xor eax,eax
    pop r12
    pop rbx
    ret

remote_tls_place:                        ; rdi=stream offset, rsi=data, edx=len
    mov rax,rdi
    lea rcx,[rax+rdx]
    cmp rcx,RM_TLS_RX_CAP
    ja .no
    lea rdi,[remote_tls_rx]
    add rdi,rax
    mov ecx,edx
    rep movsb
    mov eax,1
    ret
.no:
    xor eax,eax
    ret

remote_tls_skip:                         ; rdi=merged bytes
    add [remote_tls_rx_off],rdi
    ret

; ============================================================================
; remote_tls_store_key(rdi = body ptr, esi = body len) -> eax = 1 ok / 0 bad
; Body may be raw token text (CR/LF/space-insensitive) or JSON {"key":"..."}.
; Stored NUL-terminated in remote_tls_upstream_key; body bytes are zeroed.
; Max 2048 key bytes.
; ============================================================================
remote_tls_store_key:
    push rbx
    push r12
    push r13
    push r14
    push r15
    mov r12,rdi                          ; body ptr
    mov r13d,esi                         ; body len
    test r13d,r13d
    jnz .go
    xor eax,eax
    jmp .done
.go:
    lea r14,[r12+r13]                    ; body end
    mov rbx,r12                          ; scan ptr
    ; try JSON: find '"key"' (case-insensitive-ish: exact 'key')
    cmp byte [rbx],'{'
    jne .raw
    ; find substring "key" inside quotes: simple scan for 'k','e','y' surrounded by quotes
.jscan:
    mov rbx,r12
.jloop:
    cmp rbx,r14
    jae .fail
    cmp byte [rbx],'"'
    jne .jn
    lea rsi,[rbx+1]
    cmp rsi,r14
    jae .fail
    ; expect 'k','e','y' then '"'
    lea rdi,[rsi]
    add rdi,3                            ; after "key"
    cmp rdi,r14
    ja .jn
    cmp byte [rsi],'k'
    jne .jn
    cmp byte [rsi+1],'e'
    jne .jn
    cmp byte [rsi+2],'y'
    jne .jn
    cmp byte [rdi],'"'
    jne .jn
    mov rsi,rdi
    inc rsi                              ; past closing quote of "key"
.jvalue:
    cmp rsi,r14
    jae .fail
    cmp byte [rsi],':'
    je .jcolon
    inc rsi
    jmp .jvalue
.jcolon:
    inc rsi
.jws:
    cmp rsi,r14
    jae .fail
    cmp byte [rsi],' '
    je .jwi
    cmp byte [rsi],9
    je .jwi
    cmp byte [rsi],10
    je .jwi
    cmp byte [rsi],13
    je .jwi
    jmp .jq
.jwi:
    inc rsi
    jmp .jws
.jq:
    cmp byte [rsi],'"'
    jne .fail
    inc rsi                              ; value start
    lea rdi,[remote_tls_upstream_key]
    xor ecx,ecx
.vcopy:
    cmp rsi,r14
    jae .fail
    cmp byte [rsi],'"'
    je .vdone
    cmp ecx,2048
    jae .fail
    mov al,[rsi]
    mov [rdi],al
    inc rdi
    inc rsi
    inc ecx
    jmp .vcopy
.vdone:
    mov byte [rdi],0
    ; zero the body (do not keep the upstream key in the RX buffer)
    mov rdi,r12
    xor eax,eax
    mov ecx,r13d
    rep stosb
    mov eax,1
    jmp .done
.jn:
    inc rbx
    jmp .jloop
.raw:
    ; raw token: strip CR/LF/space/tab/quotes from both ends
    lea rbx,[r12]                        ; start = body
    lea r14,[r12+r13]                    ; end
.rstrip_lead:
    cmp rbx,r14
    jae .fail
    mov al,[rbx]
    cmp al,' '
    je .li
    cmp al,9
    je .li
    cmp al,13
    je .li
    cmp al,10
    je .li
    cmp al,'"'
    je .li
    cmp al,39
    je .li
    jmp .lead_done
.li:
    inc rbx
    jmp .rstrip_lead
.lead_done:
    lea rsi,[r14-1]                      ; trim trailing
.rtrail:
    cmp rsi,rbx
    jb .fail
    mov al,[rsi]
    cmp al,' '
    je .ti
    cmp al,9
    je .ti
    cmp al,13
    je .ti
    cmp al,10
    je .ti
    cmp al,'"'
    je .ti
    cmp al,39
    je .ti
    jmp .trail_done
.ti:
    dec rsi
    jmp .rtrail
.trail_done:
    inc rsi
    sub rsi,rbx                          ; token len
    cmp rsi,2048
    ja .fail
    mov rdi,rbx                          ; src = token start
    lea r15,[remote_tls_upstream_key]
    mov rcx,rsi
.rcopy:
    test rcx,rcx
    jz .rdone
    mov al,[rdi]
    mov [r15],al
    inc rdi
    inc r15
    dec rcx
    jmp .rcopy
.rdone:
    mov byte [r15],0
    mov rdi,r12                          ; zero the body
    xor eax,eax
    mov ecx,r13d
    rep stosb
    mov eax,1
    jmp .done
.fail:
    xor eax,eax
.done:
    pop r15
    pop r14
    pop r13
    pop r12
    pop rbx
    ret


; ============================================================================
; remote_tls_store_config(rdi = body ptr, esi = body len) -> eax = 1 always
; Scans JSON body for optional "ip" and "host" fields:
;   {"ip":"104.21.43.151","host":"example.com"}
; Stores IP (LE-packed dword) in remote_tls_upstream_ip (0 = use build-time),
; host string in remote_tls_upstream_host + length in remote_tls_upstream_host_len.
; Does NOT zero the body (caller may still need it).
; ============================================================================
remote_tls_store_config:
    push rbx
    push r12
    push r13
    push r14
    push r15
    mov r12,rdi                          ; body ptr
    mov r13d,esi                         ; body len
    test r13d,r13d
    jz .cfg_done
    lea r14,[r12+r13]                    ; body end

    ; ---- scan for "ip" ----
    mov rbx,r12
.ip_scan:
    cmp rbx,r14
    jae .ip_none
    cmp byte [rbx],'"'
    jne .ip_next
    lea rsi,[rbx+1]
    cmp rsi,r14
    jae .ip_none
    lea rdi,[rsi]
    add rdi,2                            ; after "ip"
    cmp rdi,r14
    ja .ip_next
    cmp byte [rsi],'i'
    jne .ip_next
    cmp byte [rsi+1],'p'
    jne .ip_next
    cmp byte [rdi],'"'
    jne .ip_next
    mov rsi,rdi
    inc rsi                              ; past closing quote of "ip"
.ip_val:
    cmp rsi,r14
    jae .ip_none
    cmp byte [rsi],':'
    je .ip_colon
    inc rsi
    jmp .ip_val
.ip_colon:
    inc rsi
.ip_ws:
    cmp rsi,r14
    jae .ip_none
    cmp byte [rsi],' '
    je .ip_ws_i
    cmp byte [rsi],9
    je .ip_ws_i
    cmp byte [rsi],10
    je .ip_ws_i
    cmp byte [rsi],13
    je .ip_ws_i
    jmp .ip_q
.ip_ws_i:
    inc rsi
    jmp .ip_ws
.ip_q:
    cmp byte [rsi],'"'
    jne .ip_none
    inc rsi                              ; value start
    xor eax,eax                          ; result accumulator (LE-packed: first octet = LSB)
    mov ecx,4                            ; 4 octets expected
.ip_octet:
    xor edx,edx                          ; octet value
.ip_digit:
    cmp rsi,r14
    jae .ip_octet_done
    movzx eax,byte [rsi]
    cmp al,'0'
    jb .ip_octet_done
    cmp al,'9'
    ja .ip_octet_done
    imul edx,edx,10
    sub eax,'0'
    add edx,eax
    inc rsi
    jmp .ip_digit
.ip_octet_done:
    shl eax,8
    mov al,dl                            ; shift previous octets up, new octet in LSB
    dec ecx
    jz .ip_done_parse
    cmp rsi,r14
    jae .ip_done_parse
    cmp byte [rsi],'.'
    je .ip_next_octet
    jmp .ip_done_parse
.ip_next_octet:
    inc rsi
    jmp .ip_octet
.ip_done_parse:
    ; eax has IP in LE-packed format (first octet parsed = LSB)
    mov [remote_tls_upstream_ip],eax
.ip_none:
    ; ---- scan for "host" ----
    mov rbx,r12
.host_scan:
    cmp rbx,r14
    jae .host_none
    cmp byte [rbx],'"'
    jne .proto_next
    lea rsi,[rbx+1]
    cmp rsi,r14
    jae .host_none
    lea rdi,[rsi]
    add rdi,4                            ; after "host"
    cmp rdi,r14
    ja .proto_next
    cmp byte [rsi],'h'
    jne .proto_next
    cmp byte [rsi+1],'o'
    jne .proto_next
    cmp byte [rsi+2],'s'
    jne .proto_next
    cmp byte [rsi+3],'t'
    jne .proto_next
    cmp byte [rdi],'"'
    jne .proto_next
    mov rsi,rdi
    inc rsi                              ; past closing quote of "host"
.host_val:
    cmp rsi,r14
    jae .host_none
    cmp byte [rsi],':'
    je .host_colon
    inc rsi
    jmp .host_val
.host_colon:
    inc rsi
.host_ws:
    cmp rsi,r14
    jae .host_none
    cmp byte [rsi],' '
    je .host_ws_i
    cmp byte [rsi],9
    je .host_ws_i
    cmp byte [rsi],10
    je .host_ws_i
    cmp byte [rsi],13
    je .host_ws_i
    jmp .host_q2
.host_ws_i:
    inc rsi
    jmp .host_ws
.host_q2:
    cmp byte [rsi],'"'
    jne .host_none
    inc rsi                              ; value start
    lea rdi,[remote_tls_upstream_host]
    xor ecx,ecx
.host_copy:
    cmp rsi,r14
    jae .host_copy_done
    cmp byte [rsi],'"'
    je .host_copy_done
    cmp ecx,255
    jae .host_copy_done
    mov al,[rsi]
    mov [rdi],al
    inc rdi
    inc rsi
    inc ecx
    jmp .host_copy
.host_copy_done:
    mov byte [rdi],0
    mov [remote_tls_upstream_host_len],ecx
.host_none:
    ; ---- scan for "protocol" ----
    mov rbx,r12
.proto_scan:
    cmp rbx,r14
    jae .proto_none
    cmp byte [rbx],'"'
    jne .proto_next
    lea rsi,[rbx+1]
    cmp rsi,r14
    jae .proto_none
    lea rdi,[rsi]
    add rdi,9                            ; after "protocol"
    cmp rdi,r14
    ja .proto_next
    cmp byte [rsi],'p'
    jne .proto_next
    cmp byte [rsi+1],'r'
    jne .proto_next
    cmp byte [rsi+2],'o'
    jne .proto_next
    cmp byte [rsi+3],'t'
    jne .proto_next
    cmp byte [rsi+4],'o'
    jne .proto_next
    cmp byte [rsi+5],'c'
    jne .proto_next
    cmp byte [rsi+6],'o'
    jne .proto_next
    cmp byte [rsi+7],'l'
    jne .proto_next
    cmp byte [rdi],'"'
    jne .proto_next
    mov rsi,rdi
    inc rsi                              ; past closing quote of "protocol"
.proto_val:
    cmp rsi,r14
    jae .proto_none
    cmp byte [rsi],':'
    je .proto_colon
    inc rsi
    jmp .proto_val
.proto_colon:
    inc rsi
.proto_ws:
    cmp rsi,r14
    jae .proto_none
    cmp byte [rsi],' '
    je .proto_ws_i
    cmp byte [rsi],9
    je .proto_ws_i
    cmp byte [rsi],10
    je .proto_ws_i
    cmp byte [rsi],13
    je .proto_ws_i
    jmp .proto_q
.proto_ws_i:
    inc rsi
    jmp .proto_ws
.proto_q:
    cmp byte [rsi],'"'
    jne .proto_none
    inc rsi                              ; value start
    ; compare with "anthropic"
    mov rdi,rsi
    mov rcx,11                           ; length of "anthropic"
    lea rsi,[k_ant_str]
    repe cmpsb
    je .proto_is_ant
    ; compare with "openai"
    mov rdi,rsi
    mov rcx,6                            ; length of "openai"
    lea rsi,[k_openai_str]
    repe cmpsb
    je .proto_is_oai
    jmp .proto_none
.proto_is_ant:
    mov byte [remote_tls_protocol],1     ; anthropic
    jmp .proto_done
.proto_is_oai:
    mov byte [remote_tls_protocol],0     ; openai
.proto_done:
.proto_none:
    mov eax,1
    jmp .cfg_done
.proto_next:
    inc rbx
    jmp .proto_scan
.ip_next:
    inc rbx
    jmp .ip_scan
.cfg_done:
    pop r15
    pop r14
    pop r13
    pop r12
    pop rbx
    ret

; ============================================================================
; remote_post_tls(rdi = request JSON, esi = length) -> eax = 1 / 0
; Direct HTTPS to REMOTE_TLS_SRV_IP:REMOTE_TLS_SRV_PORT with SNI=REMOTE_TLS_HOST.
; Upstream bearer key from remote_tls_upstream_key (entered via /v1/upstream).
; Decrypted response lands in remote_body; mirrors remote_post.
; ============================================================================
remote_post_tls:
    push rbx
    push r12
    push r13
    push r14
    push r15
    mov r12,rdi                         ; req ptr
    mov r13d,esi                        ; req len
    mov qword [remote_body_len],0
    mov qword [remote_raw_off],0
    mov qword [remote_tls_rx_off],0
    mov qword [remote_tls_rx_read],0
    cmp byte [remote_tls_upstream_key],0
    je .fail                            ; no key entered yet -> fail fast
    ; ---- make sure the blob is loaded (idempotent) ----
    call remote_tls_blob_load
    test rax,rax
    jz .fail
    mov r15,rax                         ; API vtable
%ifdef TLS_DBG
    say k_tls_dbg_loaded
%endif
    ; ---- build the HTTPS request in remote_tx ----
    lea rdi,[remote_tx]
    lea r14,[rdi+RM_TX_CAP-1]
    cmp byte [remote_tls_protocol],1          ; anthropic?
    je .head_ant
    ; ---- OpenAI path ----
    cmp qword [remote_tls_upstream_host_len],0
    jz .head_ant_oai_static
    lea rsi,[k_rm_head_tls_pre]
    call http_buf_puts
    lea rsi,[remote_tls_upstream_host]
    mov rdx,[remote_tls_upstream_host_len]
    call http_buf_putn
    lea rsi,[k_rm_head_tls_post]
    call http_buf_puts
    jmp .head_ant_oai_done
.head_ant_oai_static:
    lea rsi,[k_rm_head_tls]
    call http_buf_puts
.head_ant_oai_done:
    lea rsi,[remote_tls_upstream_key]
    call http_buf_puts
    jmp .head_tail
    ; ---- Anthropic path ----
.head_ant:
    cmp qword [remote_tls_upstream_host_len],0
    jz .head_ant_static
    lea rsi,[k_rm_head_tls_ant_pre]
    call http_buf_puts
    lea rsi,[remote_tls_upstream_host]
    mov rdx,[remote_tls_upstream_host_len]
    call http_buf_putn
    lea rsi,[k_rm_head_tls_ant_mid]
    call http_buf_puts
    lea rsi,[remote_tls_upstream_key]
    call http_buf_puts
    lea rsi,[k_rm_head_tls_ant_ver]
    call http_buf_puts
    jmp .head_tail
.head_ant_static:
    lea rsi,[k_rm_head_tls_ant_pre]
    call http_buf_puts
    lea rsi,[REMOTE_TLS_HOST]
    call http_buf_puts
    lea rsi,[k_rm_head_tls_ant_mid]
    call http_buf_puts
    lea rsi,[remote_tls_upstream_key]
    call http_buf_puts
    lea rsi,[k_rm_head_tls_ant_ver]
    call http_buf_puts
.head_tail:
    lea rsi,[k_rm_tail_tls]
    call http_buf_puts
    mov rax,r13
    call http_buf_u64
    lea rsi,[k_rm_head_end_tls]
    call http_buf_puts
    mov rsi,r12
    mov rdx,r13
    call http_buf_putn
    lea rax,[remote_tx]
    sub rdi,rax
    mov r13d,edi                        ; total request bytes
    ; ---- absolute deadline for the whole exchange ----
    call net_now_ms
    add rax,RM_DEADLINE_MS
    mov [remote_tls_deadline],rax
    ; ---- connect TCP to upstream ----
    mov edi,REMOTE_TLS_SRV_IP          ; default: build-time IP
    cmp dword [remote_tls_upstream_ip],0
    mov r15d,[remote_tls_upstream_ip]  ; override with runtime IP if set
    cmovnz edi,r15d
    mov esi,REMOTE_TLS_SRV_PORT
    lea rax,[remote_tls_place]
    mov [tcpc_place],rax
    lea rax,[remote_tls_skip]
    mov [tcpc_skip],rax
    lea rdx,[remote_tls_consume]
    call tcpc_connect
%ifdef TLS_DBG
    say k_tls_dbg_conn
    test eax,eax
    jnz .conn_ok
    say k_tls_dbg_connfail
.conn_ok:
%endif
    test eax,eax
    jz .fail
    ; ---- open TLS session over the connected socket ----
    mov rax,[remote_tls_api]
    mov rax,[rax+TLS_API_OPEN]
    lea rdi,[REMOTE_TLS_HOST]          ; default: build-time SNI/Host
    cmp qword [remote_tls_upstream_host_len],0
    lea r15,[remote_tls_upstream_host] ; override with runtime host if set
    cmovnz rdi,r15
    mov esi,REMOTE_TLS_SRV_PORT
    call rax
%ifdef TLS_DBG
    test rax,rax
    jnz .open_ok
    say k_tls_dbg_openfail
    ; print absolute address of remote_tls_rx vs the pointers consume/copy use
    lea rax,[remote_tls_rx]
    mov ecx,8
    call print_hex
    say k_tls_dbg_sp
    lea rax,[remote_tls_rx_off]
    call print_hex
    call nl
    mov rax,[remote_tls_api]
    mov rax,[rax+TLS_API_LASTERR]
    lea rdi,[remote_tls_buf]
    call rax                            ; last_error(&mbedtls_err) -> eax = TLS_ERR_*
    mov ecx,eax                         ; TLS_ERR_* (e.g. -7)
    say k_tls_dbg_code                  ; "TLS: last_error=0x"
    ; print TLS_ERR_* (signed low byte) as 2-hex
    mov rax,rcx
    and rax,0xff
    mov ecx,2
    call print_hex
    say k_tls_dbg_mbed                  ; " mbedtls_err=0x"
    mov eax,[remote_tls_buf]
    mov ecx,8
    call print_hex
    call nl
    ; dump head of staged ciphertext and rx_read
    mov eax,[remote_tls_rx_off]
    say k_tls_dbg_rxbytes
    mov ecx,8
    call print_hex
    say k_tls_dbg_sp
    mov eax,[remote_tls_rx_read]
    mov ecx,8
    call print_hex
    call nl
    mov rbx,5                          ; start after the 5-byte record header mbedTLS read
    cmp [remote_tls_rx_off],rbx
    jbe .rx_dump_done
    mov r13,[remote_tls_rx_off]
    sub r13,rbx
    mov rax,24                          ; cap dump at 24 bytes
    cmp r13,rax
    cmova r13,rax
.rx_dump:
    test r13,r13
    jz .rx_dump_done
    lea rdi,[remote_tls_rx]       ; avoid RIP+index fallback: base + index
    add rdi,rbx
    movzx eax,byte [rdi]
    inc rbx
    dec r13
    mov ecx,2
    call print_hex
    say k_tls_dbg_sp
    jmp .rx_dump
.rx_dump_done:
    call nl
.open_ok:
%endif
    test rax,rax
    jz .fail_close
    mov [remote_tls_handle],rax
    %ifdef TLS_DBG
    say k_tls_dbg_openok
    %endif
    ; ---- write the request (loop: partial writes handled internally) ----
    mov rax,[remote_tls_api]
    mov rax,[rax+TLS_API_WRITE]
    mov rdi,[remote_tls_handle]
    lea rsi,[remote_tx]
    mov edx,r13d
    call rax
    test eax,eax
    js .write_fail
    cmp eax,r13d
    jne .write_fail
    %ifdef TLS_DBG
    push rax
    say k_tls_dbg_written
    mov eax,r13d
    mov ecx,8
    call print_hex
    call nl
    pop rax
    %endif
    ; ---- read loop into remote_body ----
.read_loop:
    mov rax,[remote_tls_api]
    mov rax,[rax+TLS_API_READ]
    mov rdi,[remote_tls_handle]
    lea rsi,[remote_tls_buf]
    mov edx,16384
    call rax
    test eax,eax
    js .read_fail                       ; error (incl. TLS_ERR_IO on timeout)
    jz .read_done                       ; 0 = clean close / EOF
    mov r14d,eax                        ; bytes read (rep movsb clobbers rcx)
    mov rbx,[remote_raw_off]
    lea rdx,[rbx+r14]
    cmp rdx,RM_BODY_CAP
    ja .fail_close
    lea rdi,[remote_body]
    add rdi,rbx
    lea rsi,[remote_tls_buf]
    mov ecx,r14d
    rep movsb
    add [remote_raw_off],r14
    jmp .read_loop
.read_done:
    %ifdef TLS_DBG
    push rax
    say k_tls_dbg_readdone
    mov rax,[remote_raw_off]
    mov ecx,8
    call print_hex
    call nl
    pop rax
    %endif
    ; ---- close TLS session ----
    mov rax,[remote_tls_api]
    mov rax,[rax+TLS_API_CLOSE]
    mov rdi,[remote_tls_handle]
    call rax
    call tcpc_close
    mov rax,[remote_raw_off]
    mov [remote_body_len],rax
    cmp rax,RM_BODY_CAP
    jae .no_nul
    mov byte [remote_body+rax],0
.no_nul:
    lea rdi,[remote_body]
    mov rsi,[remote_body_len]
    call remote_split_headers
    test eax,eax
    jz .split_fail
    cmp dword [remote_status],200
    jne .status_bad
    mov eax,1
    jmp .ret
.write_fail:
    %ifdef TLS_DBG
    say k_tls_dbg_writefail
    %endif
    jmp .fail_close
.read_fail:
    %ifdef TLS_DBG
    say k_tls_dbg_readfail
    mov eax,[remote_tls_api]
    mov eax,[rax+TLS_API_LASTERR]
    lea rdi,[remote_tls_buf]
    call rax
    mov rcx,rax
    and rcx,0xff
    say k_tls_dbg_code
    mov rax,rcx
    mov ecx,2
    call print_hex
    say k_tls_dbg_mbed
    mov eax,[remote_tls_buf]
    mov ecx,8
    call print_hex
    call nl
    ; dump last fatal alert (level/desc) via TLS_API_LASTALERT
    mov rax,[remote_tls_api]
    mov rax,[rax+TLS_API_LASTALERT]
    test rax,rax
    jz .alert_done
    lea rdi,[remote_tls_buf]
    call rax                            ; eax = desc, [remote_tls_buf] = level
    mov r8d,eax                         ; desc
    mov r9d,[remote_tls_buf]            ; level
    say k_tls_dbg_alert                 ; " TLS: alert level=0x"
    mov eax,r9d
    mov ecx,2
    call print_hex
    say k_tls_dbg_alert2                ; " desc=0x"
    mov eax,r8d
    mov ecx,2
    call print_hex
    call nl
.alert_done:
    %endif
    jmp .fail_close
.split_fail:
    %ifdef TLS_DBG
    say k_tls_dbg_splitfail
    %endif
    jmp .fail
.status_bad:
    %ifdef TLS_DBG
    push rax
    say k_tls_dbg_status
    mov eax,[remote_status]
    mov ecx,8
    call print_hex
    call nl
    pop rax
    %endif
    jmp .fail
.fail_close:
    mov rax,[remote_tls_api]
    mov rax,[rax+TLS_API_CLOSE]
    mov rdi,[remote_tls_handle]
    call rax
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

%endif ; BMNET_REMOTE_TLS
