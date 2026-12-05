// One boundary sample per slot.
//
// Each slot is a fresh, write-once StgIndStatic-shaped object. The writer
// publishes it the way lockCAF does; the reader spins on the pair of loads the
// generated stg_ap_* code performs, and records the very first read in which
// the header says "published". Seeing indirectee == 0 there is the state in
// which stg_ap_* enters address 0.

#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>

#define NEW 0x2222ull
#define VAL 0x3333ull

typedef struct { uint64_t info; uint64_t indirectee; uint64_t pad[2]; } slot_t; // 32B, as StgIndStatic

static slot_t *slots;
static unsigned long nslots;
static int use_fence;
static _Alignas(128) atomic_ulong bad;
static _Alignas(128) atomic_ulong samples;
static _Alignas(128) atomic_int writer_done;

static void *writer(void *arg) {
    (void)arg;
    for (unsigned long i = 0; i < nslots; i++) {
        uint64_t *p = &slots[i].info;
        __asm__ volatile(
            "mov  x9, %[val]\n\t"
            "stlr x9, [%[q]]\n\t"        // (U1) release-store indirectee
            "mov  x9, %[new]\n\t"
            "stlr x9, [%[p]]\n\t"        // (U2) release-store info
            : : [p] "r"(p), [q] "r"(p + 1), [val] "r"((uint64_t)VAL), [new] "r"((uint64_t)NEW)
            : "x9", "memory");
    }
    atomic_store_explicit(&writer_done, 1, memory_order_release);
    return NULL;
}

static void *reader(void *arg) {
    (void)arg;
    unsigned long b = 0, s = 0;
    for (unsigned long i = 0; i < nslots; i++) {
        uint64_t *p = &slots[i].info;
        uint64_t r_info, r_ind;
        for (;;) {
            if (use_fence)
                __asm__ volatile("ldr %[a],[%[p]]\n\tdmb ishld\n\tldar %[b],[%[q]]\n\t"
                                 : [a] "=&r"(r_info), [b] "=&r"(r_ind)
                                 : [p] "r"(p), [q] "r"(p + 1) : "memory");
            else
                __asm__ volatile("ldr %[a],[%[p]]\n\tldar %[b],[%[q]]\n\t"
                                 : [a] "=&r"(r_info), [b] "=&r"(r_ind)
                                 : [p] "r"(p), [q] "r"(p + 1) : "memory");
            if (r_info == NEW) break;
            if (atomic_load_explicit(&writer_done, memory_order_acquire)) goto out;
        }
        s++;
        if (r_ind != VAL) b++;
    }
out:
    atomic_fetch_add(&bad, b);
    atomic_fetch_add(&samples, s);
    return NULL;
}

int main(int argc, char **argv) {
    nslots = argc > 1 ? strtoul(argv[1], NULL, 10) : 2000000;
    use_fence = argc > 2 ? atoi(argv[2]) : 0;
    unsigned long passes = argc > 3 ? strtoul(argv[3], NULL, 10) : 1;
    size_t sz = nslots * sizeof(slot_t);
    for (unsigned long k = 0; k < passes; k++) {
        slots = mmap(NULL, sz, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
        if (slots == MAP_FAILED) { perror("mmap"); return 1; }
        atomic_store(&writer_done, 0);
        pthread_t tw, tr;
        pthread_create(&tw, NULL, writer, NULL);
        pthread_create(&tr, NULL, reader, NULL);
        pthread_join(tw, NULL);
        pthread_join(tr, NULL);
        munmap(slots, sz);
    }
    printf("fence=%d slots=%lu passes=%lu  boundary_samples=%lu  BAD(info=NEW,indirectee=0)=%lu\n",
           use_fence, nslots, passes, atomic_load(&samples), atomic_load(&bad));
    return 0;
}
