// THROWAWAY. Loads NI's real libusb, then PadTap, and checks that the pointer changes and comes back,
// and that the page ends up read-only again. Arguments: libusb PadTap.so offset-of-the-ioctl-pointer
#define _GNU_SOURCE
#include <dlfcn.h>
#include <link.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static void mode(void *p, char *out) {
    FILE *f = fopen("/proc/self/maps", "r"); char l[512]; unsigned long a, b; char m[8];
    while (fgets(l, sizeof l, f)) if (sscanf(l, "%lx-%lx %7s", &a, &b, m) == 3 && (uintptr_t)p >= a && (uintptr_t)p < b) strcpy(out, m);
    fclose(f);
}
int main(int c, char **v) {
    void *u = dlopen(v[1], RTLD_NOW | RTLD_GLOBAL); if (!u) { puts(dlerror()); return 2; }
    struct link_map *lm; dlinfo(u, RTLD_DI_LINKMAP, &lm);
    void **slot = (void **)(lm->l_addr + strtoul(v[3], 0, 16));
    void *lib = dlopen(v[2], RTLD_NOW); if (!lib) { puts(dlerror()); return 2; }
    extern int drive(void *, int);
    char m0[8], m1[8], m2[8]; void *before = *slot; mode(slot, m0);
    drive(lib, 1); void *during = *slot; mode(slot, m1);
    int (*init)(void **) = (int (*)(void **))dlsym(u, "libusb_init"); void *ctx = 0; int r = init(&ctx);
    drive(lib, 0); void *after = *slot; mode(slot, m2);
    Dl_info d; memset(&d, 0, sizeof d); dladdr(during, &d);
    printf("before=ioctl:%d during=PadTap:%d after=before:%d modes %s %s %s libusb_init=%d\n", before == dlsym(RTLD_DEFAULT, "ioctl"), d.dli_fname && strstr(d.dli_fname, "PadTap") != 0, after == before, m0, m1, m2, r);
    return !(after == before && during != before && !strcmp(m0, m2) && !strcmp(m0, m1));
}
