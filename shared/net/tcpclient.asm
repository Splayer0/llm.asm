; shared/net/tcpclient.asm - One active-open TCP client connection for the
; bare-metal stack (shared/net/). Sibling of netstack.asm (UDP) and dhcp.asm.
;
; Proves the path toward "LLM over HTTPS from beneath the kernel":
;   nic -> netstack (ARP/IP) -> this file (active-open TCP over IPv4)
;
; Scope: exactly one connection at a time (the recovery-agent asks one question
; and reads one answer). No congestion control, no window scaling, single SYN,
; ACKs every in-order segment. Enough to prove the transport in QEMU.
;
; Callers (nettest / a future shell):
;   net_tcp_connect(rdi = dst ip NBO dword, esi = dst port host order)
;       -> ARP-resolves (small retry budget), sends SYN.
;          eax = 1 (SYN sent) / 0 (ARP failed)
;   netstack.asm .for_us (proto 6) calls net_tcp_rx(rsi = TCP segment ptr,
;   edi = src ip NBO, edx = segment length in bytes) - always falls through.
;   net_tcp_send(rdi = data, esi = len) once ESTABLISHED; eax = 1 (sent)
;   net_tcp_close()                      -> FIN, state FIN_WAIT
;
; Received payload accumulates in net_tcp_rx_buf / net_tcp_rx_len (reset on connect).
;
; Byte-order notes (same conventions as netstack.asm):
;   * IPv4 addresses in packets are wire bytes; dword locals hold them in the
;     same order netstack.asm uses (mov [rbx + 30], r12d).
;   * 16/32-bit wire fields are big endian; swapped on load/store.
;   * Checksums reuse netstack.asm's net_csum (32-bit fold, final not ax).
;     The TCP pseudo-header + header + payload are laid out contiguously in
;     cksum_scratch in wire order before summing.

section .note.GNU-stack noalloc noexec nowrite progbits

%define TCP_CLOSED     0
%define TCP_SYN_SENT   1
%define TCP_EST        2
%define TCP_FIN_WAIT   3
%define TCP_RESET      4

%define TCP_BUF_RX     4096
%define TCP_BUF_SCR    1600            ; pseudo(12) + tcp hdr(24) + payload(<=1460) + pad
%define TCP_SEG_CAP    64              ; our own TCP header area within seg_frame

global net_tcp_connect
global net_tcp_send
global net_tcp_close
global net_tcp_poll
global net_tcp_state
global net_tcp_rx_len
global net_tcp_rx_buf
global net_tcp_rx                      ; RX hook consumed by netstack.asm (NET_TCP_CLIENT)
global g_tcp_rx                        ; alias of net_tcp_rx_buf

section .rodata

section .text

extern nic_send
extern nic_mac
extern net_poll
extern net_deadline
extern net_expired
extern net_csum
extern arp_lookup
extern arp_request
extern g_ip
extern g_gw
extern g_mask
extern g_ipid

; ═══════════════════════════════════════════════════════════════════════════
section .bss
alignb 8
net_tcp_state:  resd 1
net_tcp_rx_len: resd 1

; callers wanting the classic name can use g_tcp_rx (same storage)
g_tcp_rx equ net_tcp_rx_buf
net_tcp_rip:    resd 1                  ; peer ip (wire-order dword)
net_tcp_rport:  resw 1                  ; peer port host order
net_tcp_lport:  resw 1                  ; our port host order
tcp_snd_una:    resd 1                  ; oldest unacked seq (host order)
tcp_snd_nxt:    resd 1                  ; next seq to send (host order)
tcp_rcv_nxt:    resd 1                  ; next seq expected (host order)
net_tcp_rx_buf: resb TCP_BUF_RX
seg_frame:      resb 1600               ; eth(14)+ip(20)+tcp(24)+payload scratch
cksum_scratch:  resb TCP_BUF_SCR
tcp_arp_deadline: resq 1               ; 64-bit TSC deadline for ARP wait (net_poll clobbers rsi)

section .text

; ═══════════════════════════════════════════════════════════════════════════
; net_tcp_poll: public state query (kept simple; the real work happens in
; net_tcp_rx, driven by netstack.asm).
;   eax = current TCP state (0 closed/reset, 1 syn_sent, 2 established, ...)
; ═══════════════════════════════════════════════════════════════════════════
net_tcp_poll:
    mov     eax, [rel net_tcp_state]
    ret

; ═══════════════════════════════════════════════════════════════════════════
; resolve_peer_mac: edi = dst ip (wire dword).
;   On-link? (dst & mask) == (our ip & mask), or broadcast -> use dst.
;   Else use g_gw. Blocks with a small ARP budget like net_udp_send.
;   Returns rax = &mac (6 bytes) or 0 on failure.
; ═══════════════════════════════════════════════════════════════════════════
resolve_peer_mac:
    push    rbx
    push    r12
    mov     r12d, edi                    ; original dst
    mov     eax, edi
    xor     eax, [rel g_ip]
    and     eax, [rel g_mask]
    jz      .onlink
    mov     eax, [rel g_gw]
    test    eax, eax
    jz      .fail
    mov     r12d, eax
.onlink:
    mov     ebx, 8                       ; attempts
.try:
    mov     edi, r12d
    call    arp_lookup
    test    rax, rax
    jnz     .have
    mov     edi, r12d
    call    arp_request
    test    eax, eax
    jz      .wait
    jmp     .fail                        ; cannot even transmit
.wait:
    mov     edi, 250
    call    net_deadline
    mov     [rel tcp_arp_deadline], rax     ; keep it in bss; net_poll clobbers rsi
.poll:
    call    net_poll
    mov     edi, r12d
    call    arp_lookup
    test    rax, rax
    jnz     .have
    mov     rdi, [rel tcp_arp_deadline]
    call    net_expired
    test    eax, eax
    jz      .poll
    dec     ebx
    jnz     .try
.fail:
    xor     eax, eax
.out:
    pop     r12
    pop     rbx
    ret
.have:
    jmp     .out

; ═══════════════════════════════════════════════════════════════════════════
; fill_eth_ip_hdr: rbx -> seg_frame, edi = dst ip (wire dword), esi = IP
;   payload length (TCP header + payload), edx = proto (6).
;   Writes eth(14)+ip(20), computes IP header checksum. Returns &tcp header.
; ═══════════════════════════════════════════════════════════════════════════
fill_eth_ip_hdr:
    push    rbx
    push    r12
    push    r13
    mov     r12d, edi                    ; dst ip
    mov     r13d, esi                    ; ip payload len

    ; eth dst was written by the caller at rbx+0..5; we write src + ethertype
    mov     eax, [rel nic_mac]
    mov     [rbx + 6], eax
    movzx   eax, word [rel nic_mac + 4]
    mov     [rbx + 10], ax
    mov     word [rbx + 12], 0x0008

    ; IPv4: total = 20 + ip payload len
    mov     word [rbx + 14], 0x0045
    lea     eax, [r13d + 20]
    xchg    al, ah
    mov     [rbx + 16], ax               ; total len BE
    movzx   eax, word [rel g_ipid]
    inc     word [rel g_ipid]
    mov     [rbx + 18], ax
    mov     word [rbx + 20], 0x0040      ; DF
    mov     byte [rbx + 22], 64
    mov     byte [rbx + 23], 6
    mov     word [rbx + 24], 0           ; csum placeholder
    mov     eax, [rel g_ip]
    mov     [rbx + 26], eax
    mov     [rbx + 30], r12d             ; dst ip
    lea     rsi, [rbx + 14]
    mov     ecx, 20
    call    net_csum
    mov     [rbx + 24], ax

    lea     rax, [rbx + 34]              ; &tcp header
    pop     r13
    pop     r12
    pop     rbx
    ret

; ═══════════════════════════════════════════════════════════════════════════
; net_tcp_connect: edi = dst ip (wire dword), esi = dst port (host order)
;   -> sends SYN (with MSS option). eax = 1 (sent) / 0 (ARP failed).
; ═══════════════════════════════════════════════════════════════════════════
net_tcp_connect:
    push    rbx
    push    r12
    push    r13
    push    r14

    mov     [rel net_tcp_rip], edi
    mov     [rel net_tcp_rport], si
    mov     word [rel net_tcp_lport], 49152

    rdtsc
    mov     eax, eax
    and     eax, 0x3FFFFFFF
    mov     [rel tcp_snd_una], eax
    mov     [rel tcp_snd_nxt], eax
    add     dword [rel tcp_snd_nxt], 1        ; SYN consumes one seq
    mov     dword [rel tcp_rcv_nxt], 0
    mov     dword [rel net_tcp_state], TCP_SYN_SENT
    mov     dword [rel net_tcp_rx_len], 0

    mov     r12d, edi                        ; dst ip
    mov     r13d, esi                        ; dst port

    mov     edi, r12d
    call    resolve_peer_mac
    test    rax, rax
    jz      .fail
    mov     r14, rax                         ; &mac (6 bytes)

    lea     rbx, [rel seg_frame]
    ; eth dst (caller-fill helper expects it at rbx+0)
    mov     eax, [r14]
    mov     [rbx], eax
    movzx   eax, word [r14 + 4]
    mov     [rbx + 4], ax

    mov     edi, r12d                        ; dst ip
    mov     esi, 24                          ; ip payload len = 24 (tcp w/ mss)
    mov     edx, 6
    call    fill_eth_ip_hdr                  ; writes eth src/ethertype + ip hdr
    mov     r13, rax                         ; &tcp header (= rbx+34)

    ; TCP header: sport dport seq ack off|flags win csum urg [mss]
    mov     eax, [rel net_tcp_lport]
    xchg    al, ah
    mov     [r13], ax
    mov     eax, [rel net_tcp_rport]
    xchg    al, ah
    mov     [r13 + 2], ax
    mov     eax, [rel tcp_snd_una]
    bswap   eax
    mov     [r13 + 4], eax
    mov     dword [r13 + 8], 0
    mov     byte [r13 + 12], 0x62            ; doff=6 words, SYN
    mov     byte [r13 + 13], 0x02
    mov     ax, 0xFFFF
    xchg    al, ah
    mov     [r13 + 14], ax
    mov     word [r13 + 16], 0               ; csum placeholder
    mov     word [r13 + 18], 0               ; urgent
    mov     byte [r13 + 20], 2               ; MSS option kind=2
    mov     byte [r13 + 21], 4               ; len=4
    mov     word [r13 + 22], 0xB405          ; 1460 BE

    ; cksum image: pseudo(12) + tcp(24)
    lea     rdx, [rel cksum_scratch]
    mov     eax, [rel g_ip]
    mov     [rdx], eax
    mov     eax, r12d
    mov     [rdx + 4], eax
    mov     byte [rdx + 8], 0
    mov     byte [rdx + 9], 6
    mov     word [rdx + 10], 0x1800          ; 24 BE
    lea     rsi, [r13]
    lea     rdi, [rdx + 12]
    mov     ecx, 24
    cld
    rep     movsb
    lea     rsi, [rdx]
    mov     ecx, 36
    call    net_csum                          ; net_csum reads length from ecx
    mov     [r13 + 16], ax

    mov     rdi, rbx
    mov     esi, 14 + 20 + 24
    call    nic_send
    mov     eax, 1
    jmp     .out
.fail:
    mov     dword [rel net_tcp_state], TCP_RESET
    xor     eax, eax
.out:
    pop     r14
    pop     r13
    pop     r12
    pop     rbx
    ret

; ═══════════════════════════════════════════════════════════════════════════
; net_tcp_rx: hook from netstack.asm .for_us (proto 6).
;   rsi = TCP segment (IP header stripped), edi = src ip (wire dword),
;   edx = segment length. Always falls through (never consumes other traffic).
; ═══════════════════════════════════════════════════════════════════════════
net_tcp_rx:
    push    rbx
    push    r12
    push    r13
    push    r14
    push    r15

    cmp     dword [rel net_tcp_state], TCP_SYN_SENT
    jb      .done
    cmp     dword [rel net_tcp_state], TCP_FIN_WAIT
    ja      .done
    cmp     edi, [rel net_tcp_rip]
    jne     .done

    movzx   eax, word [rsi]                   ; src port (BE)
    xchg    al, ah
    cmp     ax, [rel net_tcp_rport]
    jne     .done
    movzx   eax, word [rsi + 2]               ; dst port (BE)
    xchg    al, ah
    cmp     ax, [rel net_tcp_lport]
    jne     .done

    mov     r12d, edx                         ; seg len
    mov     r13, rsi                          ; seg ptr

    movzx   ecx, byte [r13 + 12]
    shr     ecx, 4
    shl     ecx, 2                            ; tcp header len
    mov     r14d, ecx
    cmp     r14d, r12d
    ja      .done
    movzx   ebx, byte [r13 + 13]              ; flags

    mov     eax, [r13 + 4]                    ; seq (BE)
    bswap   eax
    mov     r8d, eax
    mov     eax, [r13 + 8]                    ; ack (BE)
    bswap   eax
    mov     r9d, eax

    cmp     dword [rel net_tcp_state], TCP_SYN_SENT
    jne     .check_est

    ; expect SYN|ACK (0x12); flags are in ebx (eax holds the peer ack number)
    and     ebx, 0x3F
    cmp     ebx, 0x12
    jne     .done
    cmp     r9d, [rel tcp_snd_nxt]
    jne     .done                             ; ack must cover our SYN
    inc     r8d                               ; peer's SYN consumes one seq
    mov     [rel tcp_rcv_nxt], r8d
    mov     [rel tcp_snd_una], r9d            ; SYN now acknowledged
    mov     dword [rel net_tcp_state], TCP_EST
    call    tcp_send_ack
    pop     r15
    pop     r14
    pop     r13
    pop     r12
    pop     rbx
    ret

.check_est:
    ; ACK required
    test    ebx, 0x10
    jz      .done
    cmp     r9d, [rel tcp_snd_una]
    jb      .done                             ; stale ack
    ; adopt new unacked (peer acknowledged our bytes)
    mov     [rel tcp_snd_una], r9d

    ; in-order enforcement: payload or FIN must start at tcp_rcv_nxt
    test    r12d, r12d
    jnz     .inorder
    test    ebx, 0x01                       ; pure FIN only when no payload
    jz      .done
.inorder:
    cmp     r8d, [rel tcp_rcv_nxt]
    jne     .done                           ; out-of-order: drop, peer retransmits

    lea     r13, [r13 + r14]                  ; -> payload
    sub     r12d, r14d                        ; payload len

    test    ebx, 0x01                         ; FIN
    jz      .payload
    add     dword [rel tcp_rcv_nxt], 1        ; FIN consumes a seq
    call    tcp_send_ack
    mov     dword [rel net_tcp_state], TCP_FIN_WAIT

.payload:
    test    r12d, r12d
    jz      .done
    ; copy payload into net_tcp_rx_buf (bounded)
    mov     eax, [rel net_tcp_rx_len]
    lea     rdi, [net_tcp_rx_buf + rax]
    cmp     eax, TCP_BUF_RX
    jae     .done
    mov     ecx, r12d
    mov     edx, TCP_BUF_RX
    sub     edx, eax
    cmp     ecx, edx
    cmova   ecx, edx
    mov     r11d, ecx                    ; rep movsb zeroes ecx
    mov     rsi, r13
    cld
    rep     movsb
    add     [rel net_tcp_rx_len], r11d
    add     [rel tcp_rcv_nxt], r11d
    call    tcp_send_ack

.done:
    pop     r15
    pop     r14
    pop     r13
    pop     r12
    pop     rbx
    ret

; ═══════════════════════════════════════════════════════════════════════════
; tcp_send_ack: sends a pure ACK for tcp_rcv_nxt, consuming tcp_snd_nxt.
; ═══════════════════════════════════════════════════════════════════════════
tcp_send_ack:
    push    rbx
    push    r12
    push    r13
    push    r14

    mov     edi, [rel net_tcp_rip]
    call    resolve_peer_mac               ; usually ARP cache hit; cheap
    test    rax, rax
    jz      .fail
    mov     r14, rax

    lea     rbx, [rel seg_frame]
    mov     eax, [r14]
    mov     [rbx], eax
    movzx   eax, word [r14 + 4]
    mov     [rbx + 4], ax

    mov     edi, [rel net_tcp_rip]
    mov     esi, 20                         ; ip payload = 20 (bare ACK)
    mov     edx, 6
    call    fill_eth_ip_hdr
    mov     r13, rax

    mov     eax, [rel net_tcp_lport]
    xchg    al, ah
    mov     [r13], ax
    mov     eax, [rel net_tcp_rport]
    xchg    al, ah
    mov     [r13 + 2], ax
    mov     eax, [rel tcp_snd_nxt]
    bswap   eax
    mov     [r13 + 4], eax
    mov     eax, [rel tcp_rcv_nxt]
    bswap   eax
    mov     [r13 + 8], eax
    mov     byte [r13 + 12], 0x50            ; doff=5 words
    mov     byte [r13 + 13], 0x10            ; ACK
    mov     ax, 0xFFFF
    xchg    al, ah
    mov     [r13 + 14], ax
    mov     word [r13 + 16], 0
    mov     word [r13 + 18], 0

    lea     rdx, [rel cksum_scratch]
    mov     eax, [rel g_ip]
    mov     [rdx], eax
    mov     eax, [rel net_tcp_rip]
    mov     [rdx + 4], eax
    mov     byte [rdx + 8], 0
    mov     byte [rdx + 9], 6
    mov     word [rdx + 10], 0x1400          ; 20 BE
    lea     rsi, [r13]
    lea     rdi, [rdx + 12]
    mov     ecx, 20
    cld
    rep     movsb
    lea     rsi, [rdx]
    mov     ecx, 32
    call    net_csum
    mov     [r13 + 16], ax

    mov     rdi, rbx
    mov     esi, 14 + 20 + 20
    call    nic_send
.fail:
    pop     r14
    pop     r13
    pop     r12
    pop     rbx
    ret

; ═══════════════════════════════════════════════════════════════════════════
; ═══════════════════════════════════════════════════════════════════════════
net_tcp_send:
    push    rbx
    push    r12
    push    r13
    push    r14
    push    r15

    cmp     dword [rel net_tcp_state], TCP_EST
    jne     .fail
    cmp     esi, 1460
    ja      .fail
    mov     r12, rdi                         ; data
    mov     r13d, esi                        ; len (kept in r13d for the whole build)

    mov     edi, [rel net_tcp_rip]
    call    resolve_peer_mac
    test    rax, rax
    jz      .fail
    mov     r14, rax

    lea     rbx, [rel seg_frame]
    mov     eax, [r14]
    mov     [rbx], eax
    movzx   eax, word [r14 + 4]
    mov     [rbx + 4], ax

    mov     edi, [rel net_tcp_rip]
    mov     eax, r13d
    add     eax, 20                        ; ip payload = tcp hdr + data
    mov     esi, eax
    mov     edx, 6
    call    fill_eth_ip_hdr
    mov     r15, rax                       ; &tcp header (inside seg_frame)

    ; copy payload after the 20-byte tcp header
    lea     rdi, [r15 + 20]
    mov     rsi, r12
    mov     ecx, r13d
    cld
    rep     movsb

    ; TCP header: sport dport seq ack off|flags win csum urg
    mov     eax, [rel net_tcp_lport]
    xchg    al, ah
    mov     [r15], ax
    mov     eax, [rel net_tcp_rport]
    xchg    al, ah
    mov     [r15 + 2], ax
    mov     eax, [rel tcp_snd_nxt]
    bswap   eax
    mov     [r15 + 4], eax
    mov     eax, [rel tcp_rcv_nxt]
    bswap   eax
    mov     [r15 + 8], eax
    mov     byte [r15 + 12], 0x50          ; doff=5 words
    mov     byte [r15 + 13], 0x18          ; PSH|ACK
    mov     ax, 0xFFFF
    xchg    al, ah
    mov     [r15 + 14], ax
    mov     word [r15 + 16], 0             ; csum placeholder
    mov     word [r15 + 18], 0

    ; pseudo-header + tcp segment into scratch, checksum it
    lea     rdx, [rel cksum_scratch]
    mov     eax, [rel g_ip]
    mov     [rdx], eax
    mov     eax, [rel net_tcp_rip]
    mov     [rdx + 4], eax
    mov     byte [rdx + 8], 0
    mov     byte [rdx + 9], 6
    mov     eax, r13d
    add     eax, 20
    xchg    al, ah                        ; BE 16-bit payload len
    mov     [rdx + 10], ax
    lea     rsi, [r15]
    lea     rdi, [rdx + 12]
    mov     eax, r13d
    add     eax, 20                       ; tcp segment length (hdr + data)
    mov     ecx, eax
    cld
    rep     movsb
    lea     rsi, [rdx]
    mov     eax, r13d
    add     eax, 32                       ; pseudo(12) + segment(20 + len)
    mov     ecx, eax
    call    net_csum
    mov     [r15 + 16], ax

    add     dword [rel tcp_snd_nxt], r13d  ; advance by data bytes only

    mov     rdi, rbx
    mov     eax, r13d
    add     eax, 14 + 20 + 20
    mov     esi, eax
    call    nic_send
    mov     eax, 1
    jmp     .out
.fail:
    xor     eax, eax
.out:
    pop     r15
    pop     r14
    pop     r13
    pop     r12
    pop     rbx
    ret

; ═══════════════════════════════════════════════════════════════════════════
; net_tcp_close: FIN|ACK. eax = 1 / 0 (not established).
; ═══════════════════════════════════════════════════════════════════════════
net_tcp_close:
    ; a peer that already sent FIN leaves us in TCP_FIN_WAIT; closing then
    ; means we still owe our own FIN (closing from EST or FIN_WAIT)
    cmp     dword [rel net_tcp_state], TCP_EST
    je      .ok
    cmp     dword [rel net_tcp_state], TCP_FIN_WAIT
    jne     .fail
.ok:
    ; FIN with no payload: reuse ack path shape but flag FIN
    push    rbx
    push    r12
    push    r13
    push    r14

    mov     edi, [rel net_tcp_rip]
    call    resolve_peer_mac
    test    rax, rax
    jz      .fail_pop
    mov     r14, rax

    lea     rbx, [rel seg_frame]
    mov     eax, [r14]
    mov     [rbx], eax
    movzx   eax, word [r14 + 4]
    mov     [rbx + 4], ax

    mov     edi, [rel net_tcp_rip]
    mov     esi, 20
    mov     edx, 6
    call    fill_eth_ip_hdr
    mov     r13, rax

    mov     eax, [rel net_tcp_lport]
    xchg    al, ah
    mov     [r13], ax
    mov     eax, [rel net_tcp_rport]
    xchg    al, ah
    mov     [r13 + 2], ax
    mov     eax, [rel tcp_snd_nxt]
    bswap   eax
    mov     [r13 + 4], eax
    mov     eax, [rel tcp_rcv_nxt]
    bswap   eax
    mov     [r13 + 8], eax
    mov     byte [r13 + 12], 0x50
    mov     byte [r13 + 13], 0x11            ; FIN|ACK
    mov     ax, 0xFFFF
    xchg    al, ah
    mov     [r13 + 14], ax
    mov     word [r13 + 16], 0
    mov     word [r13 + 18], 0

    lea     rdx, [rel cksum_scratch]
    mov     eax, [rel g_ip]
    mov     [rdx], eax
    mov     eax, [rel net_tcp_rip]
    mov     [rdx + 4], eax
    mov     byte [rdx + 8], 0
    mov     byte [rdx + 9], 6
    mov     word [rdx + 10], 0x1400
    lea     rsi, [r13]
    lea     rdi, [rdx + 12]
    mov     ecx, 20
    cld
    rep     movsb
    lea     rsi, [rdx]
    mov     ecx, 32
    call    net_csum
    mov     [r13 + 16], ax

    add     dword [rel tcp_snd_nxt], 1        ; FIN consumes one seq
    mov     dword [rel net_tcp_state], TCP_FIN_WAIT

    mov     rdi, rbx
    mov     esi, 14 + 40
    call    nic_send
    mov     eax, 1
    jmp     .out_pop
.fail_pop:
    xor     eax, eax
.out_pop:
    pop     r14
    pop     r13
    pop     r12
    pop     rbx
    ret
.fail:
    xor     eax, eax
    ret
