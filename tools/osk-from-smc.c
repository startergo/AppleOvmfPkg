/*
 * osk-from-smc.c - read the Apple OSK (SMC keys OSK0 + OSK1) from this Mac's own SMC.
 *
 *   osk-from-smc            print the 64-character OSK to stdout (no newline); exit 0
 *   osk-from-smc --check F  compare the host OSK with file F without printing it; exit 0 if equal
 *
 * Exit 1 if the host has no usable OSK. Intel Macs carry the key in the SMC. Apple silicon Macs
 * answer the read with zero bytes, which this tool treats as "no key".
 * Used by tools/osk.sh, which falls back to vm/osk.txt.
 *
 * SMC access as in Amit Singh, "'TPM DRM' In Mac OS X: A Myth That Won't Die" (osxbook.com, 2007):
 * AppleSMC user client, selector 2, command 5 (read key).
 *
 * Build (universal, as tools/osk.sh does; runs on Intel Macs, the only ones whose SMC holds the OSK):
 *   clang -O2 -Wall -Wno-multichar -arch x86_64 -arch arm64 -mmacosx-version-min=10.13 \
 *         -o osk-from-smc osk-from-smc.c -framework IOKit
 */
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <IOKit/IOKitLib.h>

enum { kSMCUserClientSelector = 2, kSMCCmdReadKey = 5 };

typedef struct {
    uint32_t key;
    uint8_t  vers[6];
    uint8_t  pLimitData[16];
    struct { uint32_t dataSize; uint32_t dataType; uint8_t dataAttributes; } keyInfo;
    uint8_t  result;
    uint8_t  status;
    uint8_t  data8;
    uint32_t data32;
    uint8_t  bytes[32];
} SMCParam;

_Static_assert(sizeof(SMCParam) == 80, "SMCParam layout");
_Static_assert(offsetof(SMCParam, keyInfo) == 28, "keyInfo offset");
_Static_assert(offsetof(SMCParam, result) == 40, "result offset");
_Static_assert(offsetof(SMCParam, data8) == 42, "data8 offset");
_Static_assert(offsetof(SMCParam, bytes) == 48, "bytes offset");

static int read_key32(io_connect_t conn, uint32_t key, uint8_t out32[32])
{
    SMCParam in, out;
    size_t n = sizeof out;
    memset(&in, 0, sizeof in);
    memset(&out, 0, sizeof out);
    in.key = key;
    in.keyInfo.dataSize = 32;
    in.data8 = kSMCCmdReadKey;
    kern_return_t kr = IOConnectCallStructMethod(conn, kSMCUserClientSelector, &in, sizeof in, &out, &n);
    if (kr != KERN_SUCCESS) {
        fprintf(stderr, "osk-from-smc: SMC read %c%c%c%c failed (kr=0x%x)\n",
                (char)(key >> 24), (char)(key >> 16), (char)(key >> 8), (char)key, kr);
        return -1;
    }
    if (out.result != 0) {
        fprintf(stderr, "osk-from-smc: SMC read %c%c%c%c: SMC result 0x%02x (key not present?)\n",
                (char)(key >> 24), (char)(key >> 16), (char)(key >> 8), (char)key, out.result);
        return -1;
    }
    memcpy(out32, out.bytes, 32);
    return 0;
}

int main(int argc, char **argv)
{
    const char *check = NULL;
    if (argc == 3 && strcmp(argv[1], "--check") == 0) {
        check = argv[2];
    } else if (argc != 1) {
        fprintf(stderr, "usage: %s [--check OSKFILE]\n", argv[0]);
        return 2;
    }

    io_service_t svc = IOServiceGetMatchingService(MACH_PORT_NULL /* default main port, any SDK */, IOServiceMatching("AppleSMC"));
    if (!svc) {
        fprintf(stderr, "osk-from-smc: no AppleSMC service\n");
        return 1;
    }
    io_connect_t conn = 0;
    kern_return_t kr = IOServiceOpen(svc, mach_task_self(), 0, &conn);
    IOObjectRelease(svc);
    if (kr != KERN_SUCCESS) {
        fprintf(stderr, "osk-from-smc: cannot open AppleSMC (kr=0x%x)\n", kr);
        return 1;
    }

    uint8_t osk[64];
    int bad = read_key32(conn, 'OSK0', osk) || read_key32(conn, 'OSK1', osk + 32);
    IOServiceClose(conn);
    if (bad) {
        return 1;
    }

    /* The OSK is 64 printable ASCII characters; anything else (e.g. zeros on Apple silicon) is not a key. */
    for (int i = 0; i < 64; i++) {
        if (osk[i] < 0x20 || osk[i] > 0x7e) {
            fprintf(stderr, "osk-from-smc: host SMC returned no usable OSK (not 64 printable characters)\n");
            return 1;
        }
    }

    if (check) {
        char buf[66];
        FILE *f = fopen(check, "r");
        if (!f) {
            perror(check);
            return 1;
        }
        size_t n = fread(buf, 1, sizeof buf, f);
        fclose(f);
        while (n > 0 && (buf[n - 1] == '\n' || buf[n - 1] == '\r')) {
            n--;
        }
        int same = (n == 64 && memcmp(buf, osk, 64) == 0);
        printf("%s: %s the host SMC OSK\n", check, same ? "matches" : "does NOT match");
        return same ? 0 : 1;
    }

    fwrite(osk, 1, 64, stdout);
    return 0;
}
