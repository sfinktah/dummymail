; Linux x86-64 SysV. Export only the primitives needed by dkim_2ton.c.
; Keep HeavyThing's internal memcpy, allocator and other symbols private.
include 'ht_defaults.inc'
public_funcs = 0
include 'dataseg_macros.inc'
section '.text' executable align 16
ht$codeseg = $
include 'align_macros.inc'
include 'call.inc'
include 'cleartext.inc'
include 'rdtsc.inc'
include 'breakpoint.inc'
include 'sleeps.inc'
include 'syscall.inc'
include 'tui_ansi.inc'
include 'profiler.inc'
include '.test-build/heap.inc'
include 'memfuncs.inc'
include 'math.inc'
include 'sha2.inc'
include 'bigint.inc'
include 'curve25519.inc'
include 'ed25519.inc'

macro bridge name, target {
    public name
    name:
        jmp target
}

bridge ht_heap_init, heap$init
bridge ht_integer, bigint$new_encoded
bridge ht_length, bigint$bytecount
bridge ht_encode, bigint$encode
bridge ht_destroy, bigint$destroy
bridge ht_monty, monty$new
bridge ht_power, monty$doit
bridge ht_release, monty$destroy
bridge ht_ed_verify, ed25519$verify

public mail_sha256
mail_sha256:
    push rdx rsi rdi
    sub rsp, sha256_state_size
    mov rdi, rsp
    call sha256$init
    mov rdi, rsp
    mov rsi, [rsp + sha256_state_size]
    mov rdx, [rsp + sha256_state_size + 8]
    call sha256$update
    mov rdi, rsp
    mov rsi, [rsp + sha256_state_size + 16]
    xor edx, edx
    call sha256$final
    add rsp, sha256_state_size + 24
    xor eax, eax
    ret

include 'ht_data.inc'
section '.note.GNU-stack'
