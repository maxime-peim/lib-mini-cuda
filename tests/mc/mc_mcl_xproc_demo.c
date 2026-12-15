/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 The libmc authors
 * SPDX-License-Identifier: MIT
 *
 * mc_mcl_xproc_demo — remap another process's GPU pages with HBM allocated
 * by this one, through that process's UVM fd.
 *
 * The child (the target) brings up libmc, fills a 2 MiB device buffer with
 * pattern A, and sends its UVM fd over SCM_RIGHTS together with the
 * buffer's VA and the GPU UUID it registered.  The parent (the controller)
 * allocates vidmem B in its own client and fills it with pattern B through
 * its own context.  It then unmaps the child's range and maps B there with
 * its own RM fd and client.  No CPU mapping is involved anywhere.
 *
 *   1. The child, through its unchanged VA and its own libmc copies, reads
 *      pattern B: the VA reaches the parent's pages.
 *   2. The child writes pattern C; the parent reads C through its own
 *      mapping of B: both VAs hit the same HBM.
 *   3. The parent unmaps and maps again; the child still reads C.
 *
 * Both processes drive the same GPU.  Usage: mc_mcl_xproc_demo [--device N]
 */
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

#define MCL_ENABLE_UNSTABLE_API 1
#include "mc_test_helpers.h"

#include <mc/mc.h>
#include <mc/mc_interop.h>
#include <mc/mcl.h>

#include <class/cl0040.h> /* NV01_MEMORY_LOCAL_USER */
#include <nvos.h>

/* The context's interop handles and fds.  Each reads as 0 or -1 for one the
 * context does not have, and the demos check that value. */
static uint32_t interop_rm_handle(mc_ctx_t *ctx, mc_interop_rm_t which) {
    uint32_t h = 0;

    (void)mc_interop_rm_handle(ctx, which, &h);
    return h;
}

static int interop_fd(mc_ctx_t *ctx, mc_interop_fd_t which) {
    int fd = -1;

    (void)mc_interop_fd(ctx, which, &fd);
    return fd;
}

#define LEN (2u << 20)
#define PAT_A 0xaaaa0000u
#define PAT_B 0xbbbb0000u
#define PAT_C 0xcccc0000u

struct offer {
    NvU64 va;
    NvU64 len;
    uint8_t uuid[16];
};

/* One byte from the peer: a step name, or 'X' if it gave up. */
static char recv_step(int sock) {
    char c = 'X';
    return read(sock, &c, 1) == 1 ? c : 'X';
}

static void send_step(int sock, char c) {
    if (write(sock, &c, 1) != 1) {
        perror("write");
    }
}

static int send_fd(int sock, int fd, const struct offer *o) {
    char cbuf[CMSG_SPACE(sizeof(int))] = {};
    struct iovec iov = {(void *)o, sizeof(*o)};
    struct msghdr msg = {
        .msg_iov = &iov, .msg_iovlen = 1, .msg_control = cbuf, .msg_controllen = sizeof(cbuf)};
    struct cmsghdr *c = CMSG_FIRSTHDR(&msg);

    c->cmsg_level = SOL_SOCKET;
    c->cmsg_type = SCM_RIGHTS;
    c->cmsg_len = CMSG_LEN(sizeof(int));
    memcpy(CMSG_DATA(c), &fd, sizeof(int));
    return sendmsg(sock, &msg, 0) == (ssize_t)sizeof(*o) ? 0 : -1;
}

static int recv_fd(int sock, struct offer *o) {
    char cbuf[CMSG_SPACE(sizeof(int))] = {};
    struct iovec iov = {o, sizeof(*o)};
    struct msghdr msg = {
        .msg_iov = &iov, .msg_iovlen = 1, .msg_control = cbuf, .msg_controllen = sizeof(cbuf)};
    struct cmsghdr *c;
    int fd;

    if (recvmsg(sock, &msg, 0) != (ssize_t)sizeof(*o)) {
        return -1;
    }

    c = CMSG_FIRSTHDR(&msg);
    if (c == nullptr || c->cmsg_type != SCM_RIGHTS) {
        return -1;
    }

    memcpy(&fd, CMSG_DATA(c), sizeof(int));
    return fd;
}

static int h2d(mc_ctx_t *ctx, void *dev, uint32_t *host, uint32_t pattern) {
    mc_test_seed_pattern(host, LEN / 4, pattern);
    return mc_memcpy(ctx, dev, host, LEN) == MC_OK;
}

static int d2h_is(mc_ctx_t *ctx, uint32_t *host, void *dev, uint32_t pattern) {
    memset(host, 0, LEN);
    return mc_memcpy(ctx, host, dev, LEN) == MC_OK &&
           mc_test_verify_pattern(host, LEN / 4, pattern, nullptr);
}

/* ── The target ─────────────────────────────────────────────────────────── */
static int child(int sock, int device) {
    mc_init_params_t ip = {.size = sizeof(mc_init_params_t), .features = 0, .device = device};
    mc_ctx_t *ctx = nullptr;
    uint32_t *host;
    void *dev;
    struct offer o = {.len = LEN};
    int ok = 0;

    if (mc_init_ex(&ctx, &ip) != MC_OK) {
        send_step(sock, 'X');
        return 1;
    }

    if (mc_malloc_host(ctx, LEN, (void **)&host) != MC_OK) {
        return 1;
    }

    if (mc_malloc_device(ctx, LEN, (void **)&dev) != MC_OK) {
        return 1;
    }

    if (host == nullptr || dev == nullptr || !h2d(ctx, dev, host, PAT_A) ||
        !d2h_is(ctx, host, dev, PAT_A) || mc_interop_gpu_uuid(ctx, o.uuid) != MC_OK) {
        goto out;
    }

    o.va = (NvU64)(uintptr_t)dev;
    if (send_fd(sock, interop_fd(ctx, MC_INTEROP_FD_UVM), &o) != 0) {
        goto out;
    }

    if (recv_step(sock) != 'M') { /* parent mapped B at our VA */
        goto out;
    }

    if (!d2h_is(ctx, host, dev, PAT_B)) {
        fprintf(stderr, "child: VA does not read the parent's pattern\n");
        goto out;
    }

    printf("child: VA 0x%llx reads the parent's HBM\n", (unsigned long long)o.va);
    if (!h2d(ctx, dev, host, PAT_C)) {
        goto out;
    }

    send_step(sock, 'W');

    if (recv_step(sock) != 'R') { /* parent remapped */
        goto out;
    }

    if (!d2h_is(ctx, host, dev, PAT_C)) {
        fprintf(stderr, "child: data gone after the remap\n");
        goto out;
    }

    printf("child: still reads its writes after a second remap\n");
    ok = 1;

out:
    send_step(sock, ok ? 'D' : 'X');
    recv_step(sock); /* let the parent unmap before libmc frees the range */
    if (host) {
        MC_TEST_MUST(mc_free(ctx, host));
    }

    if (dev) {
        MC_TEST_MUST(mc_free(ctx, dev));
    }

    MC_TEST_MUST(mc_fini(ctx));
    return ok ? 0 : 1;
}

/* ── The controller ─────────────────────────────────────────────────────── */
static NvHandle alloc_vidmem(mcl_session_t *s, NvHandle device) {
    NV_MEMORY_ALLOCATION_PARAMS mp = {};
    NvHandle h = 0;
    NV_STATUS st;

    mp.owner = mcl_session_client(s);
    mp.type = NVOS32_TYPE_IMAGE;
    mp.attr = DRF_DEF(OS32, _ATTR, _LOCATION, _VIDMEM) |
              DRF_DEF(OS32, _ATTR, _PHYSICALITY, _ALLOW_NONCONTIGUOUS);
    mp.size = LEN;
    st = mcl_rm_alloc(s, device, NV01_MEMORY_LOCAL_USER, &mp, &h);
    if (st != NV_OK) {
        fprintf(stderr, "parent: vidmem alloc 0x%x\n", st);
    }

    return st == NV_OK ? h : 0;
}

/* Point [va, va+LEN) of the VA space behind `uvm_fd` at `mem`. */
static NV_STATUS remap(int uvm_fd, const uint8_t uuid[16], NvU64 va, mc_ctx_t *ctx, NvHandle mem) {
    NV_STATUS st = mcl_uvm_unmap_external(uvm_fd, uuid, va, LEN);

    if (st == NV_OK) {
        st = mcl_uvm_map_external(uvm_fd, uuid, va, LEN, 0, interop_fd(ctx, MC_INTEROP_FD_DEV),
                                  interop_rm_handle(ctx, MC_INTEROP_RM_CLIENT), mem);
    }

    return st;
}

static int parent(int sock, int device, pid_t pid) {
    mc_init_params_t ip = {.size = sizeof(mc_init_params_t), .features = 0, .device = device};
    mc_ctx_t *ctx = nullptr;
    mcl_session_t *s = nullptr;
    uint32_t *host = nullptr;
    void *mine = nullptr;
    NvHandle b = 0;
    NvHandle device_h;
    struct offer o;
    uint8_t uuid[16];
    int fd = -1;
    int ok = 0;
    int status = 1;
    NV_STATUS st;

    if (mc_init_ex(&ctx, &ip) != MC_OK) {
        goto out;
    }

    device_h = interop_rm_handle(ctx, MC_INTEROP_RM_DEVICE);
    if (mcl_session_adopt(interop_fd(ctx, MC_INTEROP_FD_CTL),
                          interop_rm_handle(ctx, MC_INTEROP_RM_CLIENT), &s) != NV_OK ||
        mc_interop_gpu_uuid(ctx, uuid) != MC_OK) {
        goto out;
    }

    if (mc_malloc_host(ctx, LEN, (void **)&host) != MC_OK) {
        return 1;
    }

    if (mc_malloc_device(ctx, LEN, (void **)&mine) != MC_OK) {
        return 1;
    }

    b = alloc_vidmem(s, device_h);
    if (host == nullptr || mine == nullptr || b == 0) {
        goto out;
    }

    /* Fill B through our own VA: point our buffer at it and copy in. */
    st = remap(interop_fd(ctx, MC_INTEROP_FD_UVM), uuid, (NvU64)(uintptr_t)mine, ctx, b);
    if (st != NV_OK || !h2d(ctx, mine, host, PAT_B)) {
        fprintf(stderr, "parent: own remap 0x%x\n", st);
        goto out;
    }

    fd = recv_fd(sock, &o);
    if (fd < 0) {
        fprintf(stderr, "parent: no fd from the child\n");
        goto out;
    }

    printf("parent: got the child's UVM fd %d, VA 0x%llx\n", fd, (unsigned long long)o.va);
    if (memcmp(o.uuid, uuid, 16) != 0) {
        fprintf(stderr, "parent: note: GPU instance UUIDs differ\n");
    }

    st = remap(fd, o.uuid, o.va, ctx, b);
    if (st != NV_OK) {
        fprintf(stderr, "parent: remap in the child's VA space: 0x%x\n", st);
        goto out;
    }

    send_step(sock, 'M');
    if (recv_step(sock) != 'W') {
        goto out;
    }

    if (!d2h_is(ctx, host, mine, PAT_C)) {
        fprintf(stderr, "parent: the child's write is not in B\n");
        goto out;
    }

    printf("parent: the child's write landed in B\n");

    st = remap(fd, o.uuid, o.va, ctx, b);
    if (st != NV_OK) {
        fprintf(stderr, "parent: second remap: 0x%x\n", st);
        goto out;
    }

    send_step(sock, 'R');
    ok = recv_step(sock) == 'D';

out:
    if (!ok) {
        send_step(sock, 'X'); /* unblock a child still waiting */
    }

    if (fd >= 0) {
        mcl_uvm_unmap_external(fd, o.uuid, o.va, LEN);
        close(fd);
    }

    send_step(sock, 'U'); /* the child may free its range now */
    if (waitpid(pid, &status, 0) == pid) {
        ok = ok && WIFEXITED(status) && WEXITSTATUS(status) == 0;
    } else {
        ok = 0;
    }

    if (mine) {
        MC_TEST_MUST(mc_free(ctx, mine)); /* unmaps B from our VA */
    }

    if (b) {
        mcl_rm_free(s, device_h, b);
    }

    if (host) {
        MC_TEST_MUST(mc_free(ctx, host));
    }

    mcl_session_close(s);
    if (ctx) {
        MC_TEST_MUST(mc_fini(ctx));
    }

    printf("%s\n", ok ? "PASS" : "FAIL");
    return ok ? 0 : 1;
}

int main(int argc, char **argv) {
    int device = 0;
    int sv[2];
    pid_t pid;

    if (mc_test_extract_device(argc, argv, &device) < 0) {
        return 2;
    }

    /* A peer that died must not kill us mid-cleanup: writes then fail with
     * EPIPE, which the protocol already treats as the peer giving up. */
    signal(SIGPIPE, SIG_IGN);
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv) != 0) {
        perror("socketpair");
        return 1;
    }

    fflush(stdout);
    pid = fork();
    if (pid < 0) {
        perror("fork");
        return 1;
    }

    if (pid == 0) {
        int r;

        close(sv[0]);
        r = child(sv[1], device);
        fflush(stdout); /* _exit skips stdio */
        _exit(r);
    }

    close(sv[1]);
    return parent(sv[0], device, pid);
}
