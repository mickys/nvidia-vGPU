#include "osvgpu/ioctl.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>

static int parse_hex(const char *text, uint32_t *out, int nonzero)
{
    char *end = NULL;
    unsigned long value;

    if (text[0] == '0' && (text[1] == 'x' || text[1] == 'X'))
        text += 2;
    value = strtoul(text, &end, 16);
    if (end == text || *end != '\0' || value > 0xfffffffful)
        return 0;
    if (nonzero && value == 0)
        return 0;
    *out = (uint32_t)value;
    return 1;
}

static int parse_pfn(const char *text, uint32_t *out)
{
    return parse_hex(text, out, 1);
}

static void print_dwords(const char *label, const uint32_t *words, int count)
{
    int i;

    printf("%s", label);
    for (i = 0; i < count; i++)
        printf(" %08x", words[i]);
    printf("\n");
}

int main(int argc, char **argv)
{
    HANDLE device;
    osvgpu_result result;
    DWORD got = 0;
    BOOL ok;
    uint32_t pfns[2];
    void *in_buf = NULL;
    DWORD in_len = 0;

    int peek = 0;
    DWORD ioctl = OSVGPU_IOCTL_HANDSHAKE;
    uint32_t peek_pfns[3];
    uint32_t root_in[7];
    uint32_t share_in[7];
    uint32_t sub_in[7];
    uint32_t static_in[7];
    uint32_t memory_in[7];
    uint32_t ctx_in[7];
    uint32_t userd_in[7];
    uint32_t gpfifo_in[7];
    uint32_t vas_in[7];
    uint32_t virt_in[7];
    uint32_t map_in[7];
    uint32_t tsg_in[7];
    uint32_t rearm_mode = 0;

    if (argc >= 2 && strcmp(argv[1], "--peek") == 0)
        peek = 1;
    if (argc == 9 && strcmp(argv[1], "--alloc-root") == 0) {
        int i;

        for (i = 0; i < 2; i++) {
            if (!parse_pfn(argv[2 + i], &root_in[i])) {
                printf("usage: osvgpu-handshake --alloc-root <send> <recv> <lo> <hi> <put> <get> <msg>\n");
                return 1;
            }
        }
        for (i = 2; i < 6; i++) {
            if (!parse_hex(argv[2 + i], &root_in[i], 0)) {
                printf("usage: osvgpu-handshake --alloc-root <send> <recv> <lo> <hi> <put> <get> <msg>\n");
                return 1;
            }
        }
        if (!parse_pfn(argv[8], &root_in[6])) {
            printf("usage: osvgpu-handshake --alloc-root <send> <recv> <lo> <hi> <put> <get> <msg>\n");
            return 1;
        }
        in_buf = root_in;
        in_len = sizeof root_in;
        ioctl = OSVGPU_IOCTL_ALLOC_ROOT;
    } else if (argc == 9 && strcmp(argv[1], "--share-device") == 0) {
        int i;

        for (i = 0; i < 2; i++) {
            if (!parse_pfn(argv[2 + i], &share_in[i])) {
                printf("usage: osvgpu-handshake --share-device <send> <recv> <lo> <hi> <put> <get> <msg>\n");
                return 1;
            }
        }
        for (i = 2; i < 6; i++) {
            if (!parse_hex(argv[2 + i], &share_in[i], 0)) {
                printf("usage: osvgpu-handshake --share-device <send> <recv> <lo> <hi> <put> <get> <msg>\n");
                return 1;
            }
        }
        if (!parse_pfn(argv[8], &share_in[6])) {
            printf("usage: osvgpu-handshake --share-device <send> <recv> <lo> <hi> <put> <get> <msg>\n");
            return 1;
        }
        in_buf = share_in;
        in_len = sizeof share_in;
        ioctl = OSVGPU_IOCTL_SHARE_DEVICE;
    } else if (argc == 9 && strcmp(argv[1], "--subdevice") == 0) {
        int i;

        for (i = 0; i < 2; i++) {
            if (!parse_pfn(argv[2 + i], &sub_in[i])) {
                printf("usage: osvgpu-handshake --subdevice <send> <recv> <lo> <hi> <put> <get> <msg>\n");
                return 1;
            }
        }
        for (i = 2; i < 6; i++) {
            if (!parse_hex(argv[2 + i], &sub_in[i], 0)) {
                printf("usage: osvgpu-handshake --subdevice <send> <recv> <lo> <hi> <put> <get> <msg>\n");
                return 1;
            }
        }
        if (!parse_pfn(argv[8], &sub_in[6])) {
            printf("usage: osvgpu-handshake --subdevice <send> <recv> <lo> <hi> <put> <get> <msg>\n");
            return 1;
        }
        in_buf = sub_in;
        in_len = sizeof sub_in;
        ioctl = OSVGPU_IOCTL_SUBDEVICE;
    } else if (argc == 9 && strcmp(argv[1], "--static-info") == 0) {
        int i;

        for (i = 0; i < 2; i++) {
            if (!parse_pfn(argv[2 + i], &static_in[i])) {
                printf("usage: osvgpu-handshake --static-info <send> <recv> <lo> <hi> <put> <get> <msg>\n");
                return 1;
            }
        }
        for (i = 2; i < 6; i++) {
            if (!parse_hex(argv[2 + i], &static_in[i], 0)) {
                printf("usage: osvgpu-handshake --static-info <send> <recv> <lo> <hi> <put> <get> <msg>\n");
                return 1;
            }
        }
        if (!parse_pfn(argv[8], &static_in[6])) {
            printf("usage: osvgpu-handshake --static-info <send> <recv> <lo> <hi> <put> <get> <msg>\n");
            return 1;
        }
        in_buf = static_in;
        in_len = sizeof static_in;
        ioctl = OSVGPU_IOCTL_STATIC_INFO;
    } else if (argc == 9 && strcmp(argv[1], "--alloc-memory") == 0) {
        int i;

        for (i = 0; i < 2; i++) {
            if (!parse_pfn(argv[2 + i], &memory_in[i])) {
                printf("usage: osvgpu-handshake --alloc-memory <send> <recv> <lo> <hi> <put> <get> <msg>\n");
                return 1;
            }
        }
        for (i = 2; i < 6; i++) {
            if (!parse_hex(argv[2 + i], &memory_in[i], 0)) {
                printf("usage: osvgpu-handshake --alloc-memory <send> <recv> <lo> <hi> <put> <get> <msg>\n");
                return 1;
            }
        }
        if (!parse_pfn(argv[8], &memory_in[6])) {
            printf("usage: osvgpu-handshake --alloc-memory <send> <recv> <lo> <hi> <put> <get> <msg>\n");
            return 1;
        }
        in_buf = memory_in;
        in_len = sizeof memory_in;
        ioctl = OSVGPU_IOCTL_ALLOC_MEMORY;
    } else if (argc == 9 && strcmp(argv[1], "--alloc-ctx") == 0) {
        int i;

        for (i = 0; i < 2; i++) {
            if (!parse_pfn(argv[2 + i], &ctx_in[i])) {
                printf("usage: osvgpu-handshake --alloc-ctx <send> <recv> <lo> <hi> <put> <get> <msg>\n");
                return 1;
            }
        }
        for (i = 2; i < 6; i++) {
            if (!parse_hex(argv[2 + i], &ctx_in[i], 0)) {
                printf("usage: osvgpu-handshake --alloc-ctx <send> <recv> <lo> <hi> <put> <get> <msg>\n");
                return 1;
            }
        }
        if (!parse_pfn(argv[8], &ctx_in[6])) {
            printf("usage: osvgpu-handshake --alloc-ctx <send> <recv> <lo> <hi> <put> <get> <msg>\n");
            return 1;
        }
        in_buf = ctx_in;
        in_len = sizeof ctx_in;
        ioctl = OSVGPU_IOCTL_ALLOC_CTX;
    } else if (argc == 9 && strcmp(argv[1], "--alloc-userd") == 0) {
        int i;

        for (i = 0; i < 2; i++) {
            if (!parse_pfn(argv[2 + i], &userd_in[i])) {
                printf("usage: osvgpu-handshake --alloc-userd <send> <recv> <lo> <hi> <put> <get> <msg>\n");
                return 1;
            }
        }
        for (i = 2; i < 6; i++) {
            if (!parse_hex(argv[2 + i], &userd_in[i], 0)) {
                printf("usage: osvgpu-handshake --alloc-userd <send> <recv> <lo> <hi> <put> <get> <msg>\n");
                return 1;
            }
        }
        if (!parse_pfn(argv[8], &userd_in[6])) {
            printf("usage: osvgpu-handshake --alloc-userd <send> <recv> <lo> <hi> <put> <get> <msg>\n");
            return 1;
        }
        in_buf = userd_in;
        in_len = sizeof userd_in;
        ioctl = OSVGPU_IOCTL_ALLOC_USERD;
    } else if (argc == 9 && strcmp(argv[1], "--alloc-gpfifo") == 0) {
        int i;

        for (i = 0; i < 2; i++) {
            if (!parse_pfn(argv[2 + i], &gpfifo_in[i])) {
                printf("usage: osvgpu-handshake --alloc-gpfifo <send> <recv> <lo> <hi> <put> <get> <msg>\n");
                return 1;
            }
        }
        for (i = 2; i < 6; i++) {
            if (!parse_hex(argv[2 + i], &gpfifo_in[i], 0)) {
                printf("usage: osvgpu-handshake --alloc-gpfifo <send> <recv> <lo> <hi> <put> <get> <msg>\n");
                return 1;
            }
        }
        if (!parse_pfn(argv[8], &gpfifo_in[6])) {
            printf("usage: osvgpu-handshake --alloc-gpfifo <send> <recv> <lo> <hi> <put> <get> <msg>\n");
            return 1;
        }
        in_buf = gpfifo_in;
        in_len = sizeof gpfifo_in;
        ioctl = OSVGPU_IOCTL_ALLOC_GPFIFO;
    } else if (argc == 9 && strcmp(argv[1], "--alloc-vas") == 0) {
        int i;

        for (i = 0; i < 2; i++) {
            if (!parse_pfn(argv[2 + i], &vas_in[i])) {
                printf("usage: osvgpu-handshake --alloc-vas <send> <recv> <lo> <hi> <put> <get> <msg>\n");
                return 1;
            }
        }
        for (i = 2; i < 6; i++) {
            if (!parse_hex(argv[2 + i], &vas_in[i], 0)) {
                printf("usage: osvgpu-handshake --alloc-vas <send> <recv> <lo> <hi> <put> <get> <msg>\n");
                return 1;
            }
        }
        if (!parse_pfn(argv[8], &vas_in[6])) {
            printf("usage: osvgpu-handshake --alloc-vas <send> <recv> <lo> <hi> <put> <get> <msg>\n");
            return 1;
        }
        in_buf = vas_in;
        in_len = sizeof vas_in;
        ioctl = OSVGPU_IOCTL_ALLOC_VAS;
    } else if (argc == 9 && strcmp(argv[1], "--alloc-virt") == 0) {
        int i;

        for (i = 0; i < 2; i++) {
            if (!parse_pfn(argv[2 + i], &virt_in[i])) {
                printf("usage: osvgpu-handshake --alloc-virt <send> <recv> <lo> <hi> <put> <get> <msg>\n");
                return 1;
            }
        }
        for (i = 2; i < 6; i++) {
            if (!parse_hex(argv[2 + i], &virt_in[i], 0)) {
                printf("usage: osvgpu-handshake --alloc-virt <send> <recv> <lo> <hi> <put> <get> <msg>\n");
                return 1;
            }
        }
        if (!parse_pfn(argv[8], &virt_in[6])) {
            printf("usage: osvgpu-handshake --alloc-virt <send> <recv> <lo> <hi> <put> <get> <msg>\n");
            return 1;
        }
        in_buf = virt_in;
        in_len = sizeof virt_in;
        ioctl = OSVGPU_IOCTL_ALLOC_VIRTMEM;
    } else if (argc == 9 && strcmp(argv[1], "--map-dma") == 0) {
        int i;

        for (i = 0; i < 2; i++) {
            if (!parse_pfn(argv[2 + i], &map_in[i])) {
                printf("usage: osvgpu-handshake --map-dma <send> <recv> <lo> <hi> <put> <get> <msg>\n");
                return 1;
            }
        }
        for (i = 2; i < 6; i++) {
            if (!parse_hex(argv[2 + i], &map_in[i], 0)) {
                printf("usage: osvgpu-handshake --map-dma <send> <recv> <lo> <hi> <put> <get> <msg>\n");
                return 1;
            }
        }
        if (!parse_pfn(argv[8], &map_in[6])) {
            printf("usage: osvgpu-handshake --map-dma <send> <recv> <lo> <hi> <put> <get> <msg>\n");
            return 1;
        }
        in_buf = map_in;
        in_len = sizeof map_in;
        ioctl = OSVGPU_IOCTL_MAP_DMA;
    } else if (argc == 9 && strcmp(argv[1], "--alloc-tsg") == 0) {
        int i;

        for (i = 0; i < 2; i++) {
            if (!parse_pfn(argv[2 + i], &tsg_in[i])) {
                printf("usage: osvgpu-handshake --alloc-tsg <send> <recv> <lo> <hi> <put> <get> <msg>\n");
                return 1;
            }
        }
        for (i = 2; i < 6; i++) {
            if (!parse_hex(argv[2 + i], &tsg_in[i], 0)) {
                printf("usage: osvgpu-handshake --alloc-tsg <send> <recv> <lo> <hi> <put> <get> <msg>\n");
                return 1;
            }
        }
        if (!parse_pfn(argv[8], &tsg_in[6])) {
            printf("usage: osvgpu-handshake --alloc-tsg <send> <recv> <lo> <hi> <put> <get> <msg>\n");
            return 1;
        }
        in_buf = tsg_in;
        in_len = sizeof tsg_in;
        ioctl = OSVGPU_IOCTL_ALLOC_TSG;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push2-tail") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH2_TAIL;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push2-src256") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH2_SRC256;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push2-src512") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH2_SRC512;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push2-dma1024") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH2_DMA1024;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push2-dma256") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH2_DMA256;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push2-dma64") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH2_DMA64;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push2-dma") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH2_DMA;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push2-sema") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH2_SEMA;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push2-map") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH2_MAP;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push2-virt") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH2_VIRT;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push4-tail") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH4_TAIL;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push4-src256") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH4_SRC256;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push4-src512") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH4_SRC512;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push4-dma1024") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH4_DMA1024;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push4-dma256") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH4_DMA256;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push4-dma64") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH4_DMA64;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push4-dma") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH4_DMA;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push4-sema") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH4_SEMA;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push4-map") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH4_MAP;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push4-virt") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH4_VIRT;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push5-tail") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH5_TAIL;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push5-src256") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH5_SRC256;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push5-src512") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH5_SRC512;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push5-dma1024") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH5_DMA1024;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push5-dma256") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH5_DMA256;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push5-dma64") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH5_DMA64;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push5-dma") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH5_DMA;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push5-sema") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH5_SEMA;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push5-map") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH5_MAP;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push5-virt") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH5_VIRT;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push8-tail") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH8_TAIL;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push8-src256") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH8_SRC256;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push8-src512") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH8_SRC512;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push8-dma1024") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH8_DMA1024;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push8-dma256") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH8_DMA256;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push8-dma64") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH8_DMA64;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push8-dma") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH8_DMA;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push8-sema") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH8_SEMA;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push8-map") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH8_MAP;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push8-virt") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH8_VIRT;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push12-tail") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH12_TAIL;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push12-src256") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH12_SRC256;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push12-src512") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH12_SRC512;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push12-dma1024") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH12_DMA1024;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push12-dma256") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH12_DMA256;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push12-dma64") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH12_DMA64;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push12-dma") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH12_DMA;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push12-sema") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH12_SEMA;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push12-map") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH12_MAP;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push12-virt") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH12_VIRT;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push17-tail") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH17_TAIL;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push17-src256") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH17_SRC256;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push17-src512") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH17_SRC512;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push17-dma1024") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH17_DMA1024;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push17-dma256") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH17_DMA256;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push17-dma64") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH17_DMA64;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push17-dma") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH17_DMA;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push17-sema") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH17_SEMA;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push17-map") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH17_MAP;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push17-virt") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH17_VIRT;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push19-tail") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH19_TAIL;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push19-src256") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH19_SRC256;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push19-src512") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH19_SRC512;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push19-dma1024") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH19_DMA1024;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push19-dma256") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH19_DMA256;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push19-dma64") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH19_DMA64;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push19-dma") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH19_DMA;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push19-sema") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH19_SEMA;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push19-map") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH19_MAP;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push19-virt") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH19_VIRT;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push19") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH19;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push18-tail") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH18_TAIL;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push18-src256") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH18_SRC256;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push18-src512") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH18_SRC512;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push18-dma1024") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH18_DMA1024;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push18-dma256") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH18_DMA256;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push18-dma64") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH18_DMA64;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push18-dma") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH18_DMA;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push18-sema") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH18_SEMA;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push18-map") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH18_MAP;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push18-virt") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH18_VIRT;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push18") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH18;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push17") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH17;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push16-tail") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH16_TAIL;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push16-src256") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH16_SRC256;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push16-src512") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH16_SRC512;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push16-dma1024") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH16_DMA1024;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push16-dma256") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH16_DMA256;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push16-dma64") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH16_DMA64;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push16-dma") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH16_DMA;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push16-sema") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH16_SEMA;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push16-map") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH16_MAP;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push16-virt") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH16_VIRT;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push16") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH16;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push15-tail") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH15_TAIL;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push15-src256") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH15_SRC256;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push15-src512") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH15_SRC512;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push15-dma1024") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH15_DMA1024;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push15-dma256") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH15_DMA256;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push15-dma64") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH15_DMA64;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push15-dma") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH15_DMA;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push15-sema") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH15_SEMA;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push15-map") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH15_MAP;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push15-virt") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH15_VIRT;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push15") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH15;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push14-tail") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH14_TAIL;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push14-src256") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH14_SRC256;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push14-src512") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH14_SRC512;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push14-dma1024") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH14_DMA1024;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push14-dma256") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH14_DMA256;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push14-dma64") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH14_DMA64;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push14-dma") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH14_DMA;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push14-sema") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH14_SEMA;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push14-map") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH14_MAP;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push14-virt") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH14_VIRT;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push14") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH14;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push13-tail") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH13_TAIL;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push13-src256") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH13_SRC256;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push13-src512") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH13_SRC512;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push13-dma1024") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH13_DMA1024;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push13-dma256") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH13_DMA256;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push13-dma64") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH13_DMA64;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push13-dma") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH13_DMA;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push13-sema") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH13_SEMA;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push13-map") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH13_MAP;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push13-virt") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH13_VIRT;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push13") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH13;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push12") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH12;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push11-tail") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH11_TAIL;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push11-src256") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH11_SRC256;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push11-src512") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH11_SRC512;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push11-dma1024") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH11_DMA1024;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push11-dma256") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH11_DMA256;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push11-dma64") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH11_DMA64;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push11-dma") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH11_DMA;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push11-sema") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH11_SEMA;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push11-map") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH11_MAP;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push11-virt") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH11_VIRT;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push11") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH11;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push10-tail") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH10_TAIL;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push10-src256") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH10_SRC256;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push10-src512") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH10_SRC512;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push10-dma1024") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH10_DMA1024;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push10-dma256") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH10_DMA256;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push10-dma64") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH10_DMA64;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push10-dma") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH10_DMA;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push10-sema") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH10_SEMA;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push10-map") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH10_MAP;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push10-virt") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH10_VIRT;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push10") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH10;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push9-tail") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH9_TAIL;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push9-src256") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH9_SRC256;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push9-src512") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH9_SRC512;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push9-dma1024") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH9_DMA1024;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push9-dma256") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH9_DMA256;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push9-dma64") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH9_DMA64;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push9-dma") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH9_DMA;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push9-sema") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH9_SEMA;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push9-map") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH9_MAP;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push9-virt") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH9_VIRT;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push9") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH9;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push8") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH8;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push7-tail") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH7_TAIL;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push7-src256") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH7_SRC256;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push7-src512") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH7_SRC512;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push7-dma1024") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH7_DMA1024;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push7-dma256") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH7_DMA256;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push7-dma64") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH7_DMA64;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push7-dma") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH7_DMA;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push7-sema") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH7_SEMA;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push6-tail") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH6_TAIL;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push6-src256") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH6_SRC256;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push6-src512") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH6_SRC512;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push6-dma1024") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH6_DMA1024;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push6-dma256") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH6_DMA256;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push6-dma64") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH6_DMA64;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push6-dma") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH6_DMA;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push6-sema") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH6_SEMA;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push6-map") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH6_MAP;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push6-virt") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH6_VIRT;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push7-map") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH7_MAP;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push7-virt") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH7_VIRT;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push7") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH7;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push6") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH6;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push5") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH5;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push4") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH4;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push3-tail") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH3_TAIL;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push3-src256") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH3_SRC256;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push3-src512") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH3_SRC512;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push3-dma1024") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH3_DMA1024;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push3-dma256") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH3_DMA256;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push3-dma64") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH3_DMA64;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push3-dma") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH3_DMA;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push3-sema") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH3_SEMA;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push3-map") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH3_MAP;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push3-virt") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH3_VIRT;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push3") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH3;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push2") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH2;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-dma17") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_DMA17;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-dma16") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_DMA16;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-dma15") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_DMA15;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-dma14") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_DMA14;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-dma13") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_DMA13;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-dma12") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_DMA12;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-dma11") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_DMA11;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-dma10") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_DMA10;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-dma9") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_DMA9;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-dma8") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_DMA8;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-dma7") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_DMA7;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-dma6") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_DMA6;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-dma5") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_DMA5;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-dma4") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_DMA4;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-dma3") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_DMA3;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-dst-map") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_DST_MAP;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-dst-virt") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_DST_VIRT;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-dst2-map") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_DST2_MAP;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-dst2-virt") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_DST2_VIRT;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-dst2") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_DST2;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-dst") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_DST;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-dma2") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_DMA2;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-dma") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_DMA;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-sema") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_SEMA;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-copy") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_COPY;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push-map") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH_MAP;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push-virt") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH_VIRT;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-push") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_PUSH;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-token") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_TOKEN;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-schedule") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_SCHEDULE;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-channel") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_CHANNEL;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-map") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_MAP;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-virt") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_VIRT;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-gpfifo") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_GPFIFO;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-userd") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_USERD;
    } else if (argc == 2 && strcmp(argv[1], "--post-ce-tsg") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CE_TSG;
    } else if (argc == 2 && strcmp(argv[1], "--post-gr-copy") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_GR_COPY;
    } else if (argc == 2 && strcmp(argv[1], "--post-gr") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_GR;
    } else if (argc == 2 && strcmp(argv[1], "--post-copy") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_COPY;
    } else if (argc == 2 && strcmp(argv[1], "--post-i2m") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_I2M;
    } else if (argc == 2 && strcmp(argv[1], "--post-sema2") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_SEMA2;
    } else if (argc == 2 && strcmp(argv[1], "--post-sema") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_SEMA;
    } else if (argc == 2 && strcmp(argv[1], "--post-token") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_TOKEN;
    } else if (argc == 2 && strcmp(argv[1], "--post-schedule") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_SCHEDULE;
    } else if (argc == 2 && strcmp(argv[1], "--post-channel") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CHANNEL;
    } else if (argc == 2 && strcmp(argv[1], "--post-push-map") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_PUSH_MAP;
    } else if (argc == 2 && strcmp(argv[1], "--post-push-virt") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_PUSH_VIRT;
    } else if (argc == 2 && strcmp(argv[1], "--post-push") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_PUSH;
    } else if (argc == 2 && strcmp(argv[1], "--post-map") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_MAP;
    } else if (argc == 2 && strcmp(argv[1], "--post-virt") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_VIRT;
    } else if (argc == 2 && strcmp(argv[1], "--post-gpfifo") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_GPFIFO;
    } else if (argc == 2 && strcmp(argv[1], "--post-userd") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_USERD;
    } else if (argc == 2 && strcmp(argv[1], "--post-dma") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_DMA;
    } else if (argc == 2 && strcmp(argv[1], "--post-mem") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_MEM;
    } else if (argc == 2 && strcmp(argv[1], "--post-ctx") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_CTX;
    } else if (argc == 2 && strcmp(argv[1], "--post-tsg3") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_TSG3;
    } else if (argc == 2 && strcmp(argv[1], "--post-vas") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_VAS;
    } else if (argc == 2 && strcmp(argv[1], "--post-share") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_SHARE;
    } else if (argc == 2 && strcmp(argv[1], "--post-root") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_ROOT;
    } else if (argc == 2 && strcmp(argv[1], "--post-tsg") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_TSG;
    } else if (argc == 2 && strcmp(argv[1], "--post-guest-info") == 0) {
        in_buf = NULL;
        in_len = 0;
        ioctl = OSVGPU_IOCTL_POST_GUEST_INFO;
    } else if (argc == 2 && strcmp(argv[1], "--rearm-rings") == 0) {
        rearm_mode = OSVGPU_REARM_MODE_LO;
        in_buf = &rearm_mode;
        in_len = sizeof rearm_mode;
        ioctl = OSVGPU_IOCTL_REARM_RINGS;
    } else if (argc == 2 && strcmp(argv[1], "--kick-pending") == 0) {
        rearm_mode = OSVGPU_REARM_MODE_KICK;
        in_buf = &rearm_mode;
        in_len = sizeof rearm_mode;
        ioctl = OSVGPU_IOCTL_REARM_RINGS;
    } else if (peek && (argc == 4 || argc == 5)) {
        if (!parse_pfn(argv[2], &peek_pfns[0]) || !parse_pfn(argv[3], &peek_pfns[1])) {
            printf("usage: osvgpu-handshake --peek <send_pfn> <recv_pfn> [msg_pfn]\n");
            return 1;
        }
        peek_pfns[2] = 0;
        if (argc == 5 && !parse_pfn(argv[4], &peek_pfns[2])) {
            printf("usage: osvgpu-handshake --peek <send_pfn> <recv_pfn> [msg_pfn]\n");
            return 1;
        }
        in_buf = peek_pfns;
        in_len = argc == 5 ? 12 : 8;
        ioctl = OSVGPU_IOCTL_PEEK;
    } else if (!peek && argc == 3) {
        if (!parse_pfn(argv[1], &pfns[0]) || !parse_pfn(argv[2], &pfns[1])) {
            printf("usage: osvgpu-handshake <send_pfn> <recv_pfn>\n");
            return 1;
        }
        in_buf = pfns;
        in_len = sizeof pfns;
    } else if (!peek && argc == 2 && strcmp(argv[1], "--setup") == 0) {
        in_buf = NULL;
        in_len = 0;
    } else {
        printf("usage: osvgpu-handshake --peek <send_pfn> <recv_pfn> [msg_pfn]\n");
        printf("       osvgpu-handshake --alloc-root <send> <recv> <lo> <hi> <put> <get> <msg>\n");
        printf("       osvgpu-handshake --share-device <send> <recv> <lo> <hi> <put> <get> <msg>\n");
        printf("       osvgpu-handshake --subdevice <send> <recv> <lo> <hi> <put> <get> <msg>\n");
        printf("       osvgpu-handshake --static-info <send> <recv> <lo> <hi> <put> <get> <msg>\n");
        printf("       osvgpu-handshake --alloc-memory <send> <recv> <lo> <hi> <put> <get> <msg>\n");
        printf("       osvgpu-handshake --alloc-ctx <send> <recv> <lo> <hi> <put> <get> <msg>\n");
        printf("       osvgpu-handshake --alloc-userd <send> <recv> <lo> <hi> <put> <get> <msg>\n");
        printf("       osvgpu-handshake --alloc-gpfifo <send> <recv> <lo> <hi> <put> <get> <msg>\n");
        printf("       osvgpu-handshake --alloc-vas <send> <recv> <lo> <hi> <put> <get> <msg>\n");
        printf("       osvgpu-handshake --alloc-virt <send> <recv> <lo> <hi> <put> <get> <msg>\n");
        printf("       osvgpu-handshake --map-dma <send> <recv> <lo> <hi> <put> <get> <msg>\n");
        printf("       osvgpu-handshake --alloc-tsg <send> <recv> <lo> <hi> <put> <get> <msg>\n");
        printf("       osvgpu-handshake --post-guest-info\n");
        printf("       osvgpu-handshake --post-tsg\n");
        printf("       osvgpu-handshake --post-root\n");
        printf("       osvgpu-handshake --post-share\n");
        printf("       osvgpu-handshake --post-vas\n");
        printf("       osvgpu-handshake --post-tsg3\n");
        printf("       osvgpu-handshake --post-ctx\n");
        printf("       osvgpu-handshake --post-mem\n");
        printf("       osvgpu-handshake --post-dma\n");
        printf("       osvgpu-handshake --post-userd\n");
        printf("       osvgpu-handshake --post-gpfifo\n");
        printf("       osvgpu-handshake --post-virt\n");
        printf("       osvgpu-handshake --post-map\n");
        printf("       osvgpu-handshake --post-push\n");
        printf("       osvgpu-handshake --post-push-virt\n");
        printf("       osvgpu-handshake --post-push-map\n");
        printf("       osvgpu-handshake --post-channel\n");
        printf("       osvgpu-handshake --post-schedule\n");
        printf("       osvgpu-handshake --post-token\n");
        printf("       osvgpu-handshake --post-sema\n");
        printf("       osvgpu-handshake --post-sema2\n");
        printf("       osvgpu-handshake --post-i2m\n");
        printf("       osvgpu-handshake --post-copy\n");
        printf("       osvgpu-handshake --post-gr\n");
        printf("       osvgpu-handshake --post-gr-copy\n");
        printf("       osvgpu-handshake --post-ce-dma17\n");
        printf("       osvgpu-handshake --post-ce-dma16\n");
        printf("       osvgpu-handshake --post-ce-dma15\n");
        printf("       osvgpu-handshake --post-ce-dma14\n");
        printf("       osvgpu-handshake --post-ce-dma13\n");
        printf("       osvgpu-handshake --post-ce-dma12\n");
        printf("       osvgpu-handshake --post-ce-dma11\n");
        printf("       osvgpu-handshake --post-ce-dma10\n");
        printf("       osvgpu-handshake --post-ce-dma9\n");
        printf("       osvgpu-handshake --post-ce-dma8\n");
        printf("       osvgpu-handshake --post-ce-dma7\n");
        printf("       osvgpu-handshake --post-ce-dma6\n");
        printf("       osvgpu-handshake --post-ce-dma5\n");
        printf("       osvgpu-handshake --post-ce-dma4\n");
        printf("       osvgpu-handshake --post-ce-dma3\n");
        printf("       osvgpu-handshake --post-ce-dst-map\n");
        printf("       osvgpu-handshake --post-ce-dst-virt\n");
        printf("       osvgpu-handshake --post-ce-dst2-map\n");
        printf("       osvgpu-handshake --post-ce-dst2-virt\n");
        printf("       osvgpu-handshake --post-ce-dst2\n");
        printf("       osvgpu-handshake --post-ce-dst\n");
        printf("       osvgpu-handshake --post-ce-dma2\n");
        printf("       osvgpu-handshake --post-ce-dma\n");
        printf("       osvgpu-handshake --post-ce-sema\n");
        printf("       osvgpu-handshake --post-ce-copy\n");
        printf("       osvgpu-handshake --post-ce-push-map\n");
        printf("       osvgpu-handshake --post-ce-push-virt\n");
        printf("       osvgpu-handshake --post-ce-push\n");
        printf("       osvgpu-handshake --post-ce-token\n");
        printf("       osvgpu-handshake --post-ce-schedule\n");
        printf("       osvgpu-handshake --post-ce-channel\n");
        printf("       osvgpu-handshake --post-ce-map\n");
        printf("       osvgpu-handshake --post-ce-virt\n");
        printf("       osvgpu-handshake --post-ce-gpfifo\n");
        printf("       osvgpu-handshake --post-ce-userd\n");
        printf("       osvgpu-handshake --post-ce-tsg\n");
        printf("       osvgpu-handshake --rearm-rings\n");
        printf("       osvgpu-handshake --kick-pending\n");
        printf("       osvgpu-handshake <send_pfn> <recv_pfn>\n");
        return 1;
    }

    device = CreateFileW(L"\\\\.\\Osvgpu", GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
    if (device == INVALID_HANDLE_VALUE) {
        printf("open failed %lu\n", GetLastError());
        return 1;
    }
    memset(&result, 0, sizeof result);
    ok = DeviceIoControl(device, ioctl, in_buf, in_len, &result, sizeof result, &got, NULL);
    printf("ioctl %d bytes %lu err %lu\n", ok, got, ok ? 0 : GetLastError());
    printf("step %u nt 0x%x pci %u:%u.%u cmd %x -> %x\n",
           result.step, result.ntstatus, result.bus, result.device, result.function,
           result.command_before, result.command_after);
    printf("bar 0x%x%08x send_pfn 0x%x recv_pfn 0x%x msg_pfn 0x%x gpu_pfn 0x%x\n",
           result.bar0_hi, result.bar0_lo, result.send_pfn, result.recv_pfn, result.msg_pfn,
           result.gpu_pfn);
    printf("va 0x%x%08x\n", result.va_hi, result.va_lo);
    printf("msg28 0x%x\n", result.msg_28);
    printf("page200 0x%x\n", result.page_200);
    printf("page300 0x%x\n", result.page_300);
    printf("page380 0x%x\n", result.page_380);
    print_dwords("host_send", result.host_send, 4);
    print_dwords("ring_before", result.ring_before, 4);
    print_dwords("recv_before", result.recv_before, 4);
    print_dwords("header", result.header, 8);
    CloseHandle(device);
    return ok ? 0 : 2;
}
