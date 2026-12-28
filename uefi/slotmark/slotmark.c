/* slotmark [mark]: small stand-in for Android's bootctl, which OrangeFox of the Poco F3 does not have. Calls the phone's own boot control library.
 * Without "mark" it only reads; "mark" marks the RUNNING slot as successfully started (only if that is slot a). How to use it: docs/INSTALL.md.
 * No NDK needed, only LLVM (clang, ld.lld) and libc.so + libdl.so from the recovery's /system/lib64:
 *   clang --target=aarch64-linux-android30 -O1 -fPIE -ffreestanding -fno-stack-protector -c slotmark.c -o slotmark.o
 *   ld.lld -pie -dynamic-linker /system/bin/linker64 -z max-page-size=4096 --hash-style=both -e _start slotmark.o libc.so libdl.so -o slotmark */
typedef unsigned int u32; typedef unsigned short u16; typedef unsigned long u64;
int printf(const char*, ...); int fflush(void*); int strcmp(const char*, const char*); void exit(int); void* dlopen(const char*, int); void* dlsym(void*, const char*); char* dlerror(void);
struct bc { u32 tag; u16 mver, hver; const char *id, *name, *author; void *methods, *dso; u64 reserved[25];   /* hw_module_t, 248 bytes */
    void (*init)(struct bc*); unsigned (*slots)(struct bc*); unsigned (*current)(struct bc*); int (*mark)(struct bc*); int (*set_active)(struct bc*, unsigned); int (*set_unbootable)(struct bc*, unsigned);
    int (*bootable)(struct bc*, unsigned); const char* (*suffix)(struct bc*, unsigned); int (*successful)(struct bc*, unsigned); };
_Static_assert(__builtin_offsetof(struct bc, init) == 248, "layout");
static void show(struct bc* m) { for (unsigned i = 0; i < 2; ++i) printf("slot %u %s: bootable %d, successful %d\n", i, m->suffix(m, i), m->bootable(m, i), m->successful(m, i)); }
int main(int argc, char** argv) {
    void* h = dlopen("/system/lib64/hw/bootctrl.xiaomi_sm8250.so", 2); if (!h) { printf("dlopen: %s\n", dlerror()); return 2; }
    struct bc* m = dlsym(h, "HMI"); if (!m) { printf("no HMI\n"); return 3; }
    printf("module %08x '%s' '%s' version %x\n", m->tag, m->id, m->name, m->mver);
    if (m->tag != 0x48574D54 || strcmp(m->id, "bootctrl") || !m->init || !m->slots || !m->current || !m->mark || !m->bootable || !m->suffix || !m->successful) { printf("not the expected module\n"); return 4; }
    m->init(m); unsigned n = m->slots(m), cur = m->current(m); printf("slots %u, running %u\n", n, cur); if (n < 2 || n > 3 || cur > 1) return 5;   /* 3: the library counts every name starting with "boot", OrangeFox adds an alias boot -> boot_a */
    if (strcmp(m->suffix(m, 0), "_a") || strcmp(m->suffix(m, 1), "_b")) return 8;
    show(m);
    if (argc > 1 && !strcmp(argv[1], "mark")) { if (cur != 0) { printf("slot a is not the running one\n"); return 6; } int r = m->mark(m); printf("mark returned %d\n", r); show(m); return r || m->successful(m, 0) != 1 ? 7 : 0; }
    return 0; }
__attribute__((naked, noreturn)) void _start(void) { __asm__("mov x29, xzr\n mov x30, xzr\n mov x0, sp\n and sp, x0, #-16\n b start_c\n"); }
__attribute__((used, noreturn)) void start_c(u64* sp) { int r = main((int)sp[0], (char**)(sp + 1)); fflush(0); exit(r); }