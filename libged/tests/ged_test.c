/* SPDX-FileCopyrightText: 2026 The LineageOS Project */
/* SPDX-License-Identifier: Apache-2.0 */

#include "ged.c"

#include <assert.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdio.h>

#define GED_TEST_FAKE_FD 77
#define GED_TEST_MAX_CALLS 32

struct ged_test_call {
    unsigned int request;
    uint32_t function_id;
    int32_t package_size;
    int32_t in_size;
    int32_t out_size;
    unsigned char in[GED_MAX_BRIDGE_BUFFER];
};

static struct {
    int open_calls;
    int open_result;
    char open_path[64];
    int open_flags;
    int ioctl_calls;
    int ioctl_result;
    int close_calls;
    int closed_fds[GED_TEST_MAX_CALLS];
    struct ged_test_call calls[GED_TEST_MAX_CALLS];
    const void *out_template;
    size_t out_template_size;
} g;

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;

static void ged_test_reset(void) {
    pthread_mutex_lock(&g_lock);
    memset(&g, 0, sizeof(g));
    g.open_result = GED_TEST_FAKE_FD;
    pthread_mutex_unlock(&g_lock);
    ged_host_reset_bridge_fd();
}

int ged_host_open(const char *path, int flags) {
    pthread_mutex_lock(&g_lock);
    g.open_calls += 1;
    snprintf(g.open_path, sizeof(g.open_path), "%s", path);
    g.open_flags = flags;
    int result = g.open_result;
    pthread_mutex_unlock(&g_lock);
    return result;
}

int ged_host_close(int fd) {
    pthread_mutex_lock(&g_lock);
    if (g.close_calls < GED_TEST_MAX_CALLS) g.closed_fds[g.close_calls] = fd;
    g.close_calls += 1;
    pthread_mutex_unlock(&g_lock);
    return 0;
}

int ged_host_ioctl(int fd, unsigned int request, void *arg) {
    struct GED_BRIDGE_PACKAGE *package = arg;
    assert(package != NULL);

    pthread_mutex_lock(&g_lock);
    assert(fd == g.open_result);

    if (g.ioctl_calls < GED_TEST_MAX_CALLS) {
        struct ged_test_call *call = &g.calls[g.ioctl_calls];
        call->request = request;
        call->function_id = package->ui32FunctionID;
        call->package_size = package->i32Size;
        call->in_size = package->i32InBufferSize;
        call->out_size = package->i32OutBufferSize;
        assert(package->i32InBufferSize >= 0);
        assert((size_t)package->i32InBufferSize <= sizeof(call->in));
        memcpy(call->in, package->pvParamIn, (size_t)package->i32InBufferSize);
    }
    g.ioctl_calls += 1;

    if (g.ioctl_result == 0 && g.out_template != NULL) {
        size_t n = g.out_template_size;
        if (n > (size_t)package->i32OutBufferSize)
            n = (size_t)package->i32OutBufferSize;
        memcpy(package->pvParamOut, g.out_template, n);
    }

    int result = g.ioctl_result;
    pthread_mutex_unlock(&g_lock);
    return result;
}

static void set_out_template(const void *data, size_t size) {
    g.out_template = data;
    g.out_template_size = size;
}

static void check_abi_constants(void) {
    assert(sizeof(struct GED_BRIDGE_PACKAGE) == 40);
    assert(sizeof(struct GED_BRIDGE_IN_DMABUF_SET_NAME) == 52);
    assert(sizeof(struct GED_BRIDGE_OUT_GE_INFO) == 16);
    assert(GED_BRIDGE_IO_GE_ALLOC == 0xc0286764u);
    assert(GED_BRIDGE_IO_GE_GET == 0xc0286765u);
    assert(GED_BRIDGE_IO_GE_SET == 0xc0286766u);
    assert(GED_BRIDGE_IO_GE_INFO == 0xc0286769u);
    assert(GED_BRIDGE_IO_DMABUF_SET_NAME == 0xc028676bu);
    assert(offsetof(struct GED_BRIDGE_IN_DMABUF_SET_NAME, name) == 4);
    assert(offsetof(struct GED_BRIDGE_OUT_GE_INFO, eError) == 8);
}

static void check_lazy_open(void) {
    uint32_t sizes[22];
    struct GED_BRIDGE_OUT_GE_ALLOC alloc_out = {.ge_fd = 5, .eError = GED_OK};

    ged_test_reset();
    for (int i = 0; i < 22; ++i) sizes[i] = 64;
    set_out_template(&alloc_out, sizeof(alloc_out));

    assert(ged_ge_alloc(22, sizes) == 5);
    assert(g.open_calls == 1);
    assert(strcmp(g.open_path, "/proc/ged") == 0);
    assert((g.open_flags & O_CLOEXEC) != 0);
    assert((g.open_flags & O_ACCMODE) == O_RDONLY);
    assert((g.open_flags & (O_WRONLY | O_RDWR)) == 0);

    assert(ged_ge_alloc(22, sizes) == 5);
    assert(g.open_calls == 1);
    assert(g.ioctl_calls == 2);
    assert(g.close_calls == 0);
}

static void check_open_failure(void) {
    uint32_t sizes[22] = {0};
    uint32_t data[4] = {0};
    uint64_t unique_id = 0;

    ged_test_reset();
    g.open_result = -1;
    for (int i = 0; i < 22; ++i) sizes[i] = 64;

    assert(ged_ge_alloc(22, sizes) == -1);
    assert(ged_ge_get(1, 0, 0, 4, data) == -1);
    assert(ged_ge_set(1, 0, 0, 4, data) == -1);
    assert(ged_ge_query(1, GED_GE_QUERY_UNIQUE_ID, &unique_id) == -1);
    assert(ged_dmabuf_set_name(3, "name") == -1);
    assert(g.ioctl_calls == 0);
}

static void *race_worker(void *arg) {
    uint32_t sizes[22];
    for (int i = 0; i < 22; ++i) sizes[i] = 64;
    for (int i = 0; i < 200; ++i) {
        int ret = ged_ge_alloc(22, sizes);
        assert(ret == 5);
    }
    return arg;
}

static void check_concurrent_open(void) {
    struct GED_BRIDGE_OUT_GE_ALLOC alloc_out = {.ge_fd = 5, .eError = GED_OK};
    pthread_t threads[8];

    ged_test_reset();
    set_out_template(&alloc_out, sizeof(alloc_out));

    for (size_t i = 0; i < sizeof(threads) / sizeof(threads[0]); ++i)
        assert(pthread_create(&threads[i], NULL, race_worker, NULL) == 0);
    for (size_t i = 0; i < sizeof(threads) / sizeof(threads[0]); ++i)
        assert(pthread_join(threads[i], NULL) == 0);

    assert(g.ioctl_calls == 8 * 200);
    assert(g.open_calls >= 1);
    assert(g.close_calls == g.open_calls - 1);
}

static void check_ge_alloc(void) {
    uint32_t sizes[22];
    struct GED_BRIDGE_OUT_GE_ALLOC alloc_out = {.ge_fd = 9, .eError = GED_OK};

    for (int i = 0; i < 22; ++i) sizes[i] = (uint32_t)(100 + i);

    ged_test_reset();
    set_out_template(&alloc_out, sizeof(alloc_out));
    assert(ged_ge_alloc(22, sizes) == 9);
    assert(g.calls[0].request == 0xc0286764u);
    assert(g.calls[0].function_id == 0xc0286764u);
    assert(g.calls[0].package_size == 40);
    assert(g.calls[0].in_size == 4 + 22 * 4);
    assert(g.calls[0].out_size == 8);
    {
        int32_t region_num = 0;
        memcpy(&region_num, g.calls[0].in, sizeof(region_num));
        assert(region_num == 22);
        assert(memcmp(g.calls[0].in + 4, sizes, sizeof(sizes)) == 0);
    }

    ged_test_reset();
    set_out_template(&alloc_out, sizeof(alloc_out));
    assert(ged_ge_alloc(1, sizes) == 9);
    assert(g.calls[0].in_size == 4 + GE_ALLOC_STRUCT_NUM * 4);
    {
        int32_t region_num = 0;
        memcpy(&region_num, g.calls[0].in, sizeof(region_num));
        assert(region_num == 1);
        uint32_t first = 0;
        memcpy(&first, g.calls[0].in + 4, sizeof(first));
        assert(first == sizes[0]);
        for (size_t i = 1; i < GE_ALLOC_STRUCT_NUM; ++i) {
            uint32_t padding = 0xFFFFFFFFu;
            memcpy(&padding, g.calls[0].in + 4 + i * 4, sizeof(padding));
            assert(padding == 0);
        }
    }

    ged_test_reset();
    set_out_template(&alloc_out, sizeof(alloc_out));
    assert(ged_ge_alloc(0, sizes) == 9);
    assert(g.calls[0].in_size == 4 + GE_ALLOC_STRUCT_NUM * 4);
    {
        int32_t region_num = 0xFFu;
        memcpy(&region_num, g.calls[0].in, sizeof(region_num));
        assert(region_num == 0);
        for (size_t i = 0; i < GE_ALLOC_STRUCT_NUM; ++i) {
            uint32_t padding = 0xFFFFFFFFu;
            memcpy(&padding, g.calls[0].in + 4 + i * 4, sizeof(padding));
            assert(padding == 0);
        }
    }

    ged_test_reset();
    {
        uint32_t wide[GE_ALLOC_STRUCT_NUM + 1];
        for (size_t i = 0; i < sizeof(wide) / sizeof(wide[0]); ++i)
            wide[i] = (uint32_t)(200 + i);
        assert(ged_ge_alloc((int)(sizeof(wide) / sizeof(wide[0])), wide) == -1);
        assert(g.ioctl_calls == 0);
        assert(g.open_calls == 0);
    }

    ged_test_reset();
    assert(ged_ge_alloc(-1, sizes) == -1);
    assert(ged_ge_alloc(0x40000000, sizes) == -1);
    assert(ged_ge_alloc(4096, sizes) == -1);
    assert(ged_ge_alloc(22, NULL) == -1);
    assert(g.ioctl_calls == 0);
    assert(g.open_calls == 0);

    ged_test_reset();
    struct GED_BRIDGE_OUT_GE_ALLOC oom = {.ge_fd = 0, .eError = 2};
    set_out_template(&oom, sizeof(oom));
    assert(ged_ge_alloc(22, sizes) == -1);

    ged_test_reset();
    g.ioctl_result = -1;
    set_out_template(&alloc_out, sizeof(alloc_out));
    assert(ged_ge_alloc(22, sizes) == -1);
}

static void check_ge_get(void) {
    uint32_t got[6];
    unsigned char out_bytes[4 + 6 * 4];
    int32_t ok = GED_OK;
    uint32_t payload[6] = {11, 22, 33, 44, 55, 66};

    memcpy(out_bytes, &ok, sizeof(ok));
    memcpy(out_bytes + 4, payload, sizeof(payload));

    ged_test_reset();
    set_out_template(out_bytes, sizeof(out_bytes));
    memset(got, 0xAB, sizeof(got));
    assert(ged_ge_get(12, 3, 7, 6, got) == GED_OK);
    assert(g.calls[0].request == 0xc0286765u);
    assert(g.calls[0].in_size == 16);
    assert(g.calls[0].out_size == 4 + 6 * 4);
    {
        struct GED_BRIDGE_IN_GE_GET in;
        memcpy(&in, g.calls[0].in, sizeof(in));
        assert(in.ge_fd == 12);
        assert(in.region_id == 3);
        assert(in.uint32_offset == 7);
        assert(in.uint32_size == 6);
    }
    assert(memcmp(got, payload, sizeof(payload)) == 0);

    ged_test_reset();
    assert(ged_ge_get(1, 0, 0, 4, NULL) == -1);
    assert(ged_ge_get(1, 0, 0, -1, got) == -1);
    assert(ged_ge_get(1, 0, 0, 0x40000000, got) == -1);
    assert(ged_ge_get(1, 0, 0, 4096, got) == -1);
    assert(g.ioctl_calls == 0);

    ged_test_reset();
    int32_t invalid = 7;
    set_out_template(&invalid, sizeof(invalid));
    memset(got, 0xAB, sizeof(got));
    assert(ged_ge_get(12, 3, 7, 6, got) == 7);
    for (size_t i = 0; i < sizeof(got) / sizeof(got[0]); ++i) assert(got[i] == 0);

    ged_test_reset();
    g.ioctl_result = -1;
    set_out_template(out_bytes, sizeof(out_bytes));
    assert(ged_ge_get(12, 3, 7, 6, got) == -1);

    ged_test_reset();
    set_out_template(&ok, sizeof(ok));
    assert(ged_ge_get(12, 3, 0, 0, got) == GED_OK);
    assert(g.calls[0].out_size == 4);
}

static void check_ge_set(void) {
    uint32_t payload[5] = {1, 2, 3, 4, 5};
    int32_t ok = GED_OK;

    ged_test_reset();
    set_out_template(&ok, sizeof(ok));
    assert(ged_ge_set(21, 2, 9, 5, payload) == GED_OK);
    assert(g.calls[0].request == 0xc0286766u);
    assert(g.calls[0].in_size == 16 + 5 * 4);
    assert(g.calls[0].out_size == 4);
    {
        struct GED_BRIDGE_IN_GE_SET in;
        memcpy(&in, g.calls[0].in, sizeof(in));
        assert(in.ge_fd == 21);
        assert(in.region_id == 2);
        assert(in.uint32_offset == 9);
        assert(in.uint32_size == 5);
        assert(memcmp(g.calls[0].in + 16, payload, sizeof(payload)) == 0);
    }

    ged_test_reset();
    assert(ged_ge_set(1, 0, 0, 4, NULL) == -1);
    assert(ged_ge_set(1, 0, 0, -3, payload) == -1);
    assert(ged_ge_set(1, 0, 0, 0x40000000, payload) == -1);
    assert(ged_ge_set(1, 0, 0, 4093, payload) == -1);
    assert(g.ioctl_calls == 0);

    ged_test_reset();
    g.ioctl_result = -1;
    set_out_template(&ok, sizeof(ok));
    assert(ged_ge_set(21, 2, 9, 5, payload) == -1);

    ged_test_reset();
    int32_t failure = GED_ERROR_FAIL;
    set_out_template(&failure, sizeof(failure));
    assert(ged_ge_set(21, 2, 9, 5, payload) == GED_ERROR_FAIL);
}

static void check_ge_query(void) {
    struct GED_BRIDGE_OUT_GE_INFO info = {
        .unique_id = 0x0123456789abcdefULL, .eError = GED_OK, .reserved = 0};
    uint64_t unique_id = 0;

    ged_test_reset();
    set_out_template(&info, sizeof(info));
    assert(ged_ge_query(31, GED_GE_QUERY_UNIQUE_ID, &unique_id) == GED_OK);
    assert(unique_id == 0x0123456789abcdefULL);
    assert(g.calls[0].request == 0xc0286769u);
    assert(g.calls[0].in_size == 4);
    assert(g.calls[0].out_size == 16);
    {
        int32_t ge_fd = 0;
        memcpy(&ge_fd, g.calls[0].in, sizeof(ge_fd));
        assert(ge_fd == 31);
    }

    ged_test_reset();
    unique_id = 0xdeadbeefdeadbeefULL;
    set_out_template(&info, sizeof(info));
    assert(ged_ge_query(31, 1, &unique_id) == -1);
    assert(ged_ge_query(31, -1, &unique_id) == -1);
    assert(ged_ge_query(31, GED_GE_QUERY_UNIQUE_ID, NULL) == -1);
    assert(g.ioctl_calls == 0);
    assert(unique_id == 0xdeadbeefdeadbeefULL);

    ged_test_reset();
    struct GED_BRIDGE_OUT_GE_INFO bad = {
        .unique_id = 0x1111111111111111ULL, .eError = 4, .reserved = 0};
    unique_id = 0;
    set_out_template(&bad, sizeof(bad));
    assert(ged_ge_query(31, GED_GE_QUERY_UNIQUE_ID, &unique_id) == 4);
    assert(unique_id == 0);

    ged_test_reset();
    g.ioctl_result = -1;
    set_out_template(&info, sizeof(info));
    unique_id = 0;
    assert(ged_ge_query(31, GED_GE_QUERY_UNIQUE_ID, &unique_id) == -1);
    assert(unique_id == 0);
}

static void check_dmabuf_set_name(void) {
    int32_t ok = GED_OK;

    ged_test_reset();
    set_out_template(&ok, sizeof(ok));
    assert(ged_dmabuf_set_name(4, "gralloc_extra") == GED_OK);
    assert(g.calls[0].request == 0xc028676bu);
    assert(g.calls[0].in_size == 52);
    assert(g.calls[0].out_size == 4);
    {
        struct GED_BRIDGE_IN_DMABUF_SET_NAME in;
        memcpy(&in, g.calls[0].in, sizeof(in));
        assert(in.share_fd == 4);
        assert(strcmp(in.name, "gralloc_extra") == 0);
        for (size_t i = strlen("gralloc_extra"); i < sizeof(in.name); ++i)
            assert(in.name[i] == '\0');
    }

    ged_test_reset();
    set_out_template(&ok, sizeof(ok));
    char *tiny = malloc(4);
    assert(tiny != NULL);
    memcpy(tiny, "abc", 4);
    assert(ged_dmabuf_set_name(4, tiny) == GED_OK);
    {
        struct GED_BRIDGE_IN_DMABUF_SET_NAME in;
        memcpy(&in, g.calls[0].in, sizeof(in));
        assert(strcmp(in.name, "abc") == 0);
        for (size_t i = 3; i < sizeof(in.name); ++i) assert(in.name[i] == '\0');
    }
    free(tiny);

    ged_test_reset();
    set_out_template(&ok, sizeof(ok));
    char *empty = malloc(1);
    assert(empty != NULL);
    empty[0] = '\0';
    assert(ged_dmabuf_set_name(0, empty) == GED_OK);
    {
        struct GED_BRIDGE_IN_DMABUF_SET_NAME in;
        memcpy(&in, g.calls[0].in, sizeof(in));
        assert(in.share_fd == 0);
        for (size_t i = 0; i < sizeof(in.name); ++i) assert(in.name[i] == '\0');
    }
    free(empty);

    ged_test_reset();
    set_out_template(&ok, sizeof(ok));
    char *overlong = malloc(129);
    assert(overlong != NULL);
    memset(overlong, 'x', 128);
    overlong[128] = '\0';
    assert(ged_dmabuf_set_name(6, overlong) == GED_OK);
    {
        struct GED_BRIDGE_IN_DMABUF_SET_NAME in;
        memcpy(&in, g.calls[0].in, sizeof(in));
        assert(strlen(in.name) == GED_DMABUF_NAME_LEN - 1);
        assert(in.name[GED_DMABUF_NAME_LEN - 1] == '\0');
        for (size_t i = 0; i < GED_DMABUF_NAME_LEN - 1; ++i)
            assert(in.name[i] == 'x');
    }
    free(overlong);

    ged_test_reset();
    assert(ged_dmabuf_set_name(-1, "name") == -1);
    assert(ged_dmabuf_set_name(4, NULL) == -1);
    assert(g.ioctl_calls == 0);

    ged_test_reset();
    g.ioctl_result = -1;
    set_out_template(&ok, sizeof(ok));
    assert(ged_dmabuf_set_name(4, "name") == -1);

    ged_test_reset();
    int32_t failure = 3;
    set_out_template(&failure, sizeof(failure));
    assert(ged_dmabuf_set_name(4, "name") == 3);
}

static void check_log_disconnect(void) {
    ged_test_reset();
    ged_log_disconnect(NULL);
    ged_log_disconnect((void *)(uintptr_t)1u);
    ged_log_disconnect((void *)(uintptr_t)0x7fffffffu);

    int owned = 123;
    ged_log_disconnect(&owned);

    assert(owned == 123);
    assert(g.open_calls == 0);
    assert(g.ioctl_calls == 0);
    assert(g.close_calls == 0);
}

static void check_frame_watchdog_noop(void) {
    ged_test_reset();
    ged_fr_swd_mark_frame(0, 0, NULL, NULL);
    ged_fr_swd_mark_frame(2, 4321, (void *)&g, (void *)&g);
    ged_fr_swd_frame_destroy();
    ged_fr_swd_frame_destroy();
    assert(g.open_calls == 0);
    assert(g.ioctl_calls == 0);
    assert(g.close_calls == 0);
}

int main(void) {
    check_abi_constants();
    check_lazy_open();
    check_open_failure();
    check_concurrent_open();
    check_ge_alloc();
    check_ge_get();
    check_ge_set();
    check_ge_query();
    check_dmabuf_set_name();
    check_log_disconnect();
    check_frame_watchdog_noop();
    printf("PASS libged ABI: 5 ioctls 0xc0286764/65/66/69/6b, struct sizes "
           "40/52/16, /proc/ged O_RDONLY|O_CLOEXEC opened once under 8 racing "
           "threads, overflow and NULL guards, GE_ALLOC payload floored at 22 "
           "regions with zeroed padding, bounded NUL-terminated dmabuf name, "
           "no-op log disconnect, no-op frame watchdog\n");
    return 0;
}
