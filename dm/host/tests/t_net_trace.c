// DM_NET_TRACE (hle_net.c): the observation-only trace of what the game asks of nifm, the BSD sockets, name resolution and ssl.
// Off by default; on, each call site logs its first 8 calls, then every power of two. The trace changes no result.
#define DM_LOG_IMPL 1   // this test captures dm_log itself
#include "../hle_net.c"
__thread _Atomic int dm_host_work;
#include <assert.h>
#include <stdio.h>
#include <time.h>
#include <unistd.h>

void dm_guest_sleep_ns(int64_t ns) { struct timespec ts = {ns / 1000000000, ns % 1000000000}; nanosleep(&ts, NULL); }
void dm_guest_cond_wait_ns(pthread_cond_t *c, pthread_mutex_t *m, int64_t ns) { struct timespec ts = {ns / 1000000000, ns % 1000000000}; pthread_cond_timedwait_relative_np(c, m, &ts); }
uint64_t guest_ns(void) { struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); return (uint64_t)ts.tv_sec * 1000000000u + (uint64_t)ts.tv_nsec; }
int dm_detclock_enabled(void) { return 0; }

static char g_lines[64][256]; static int g_nlines;
void dm_log(const char *fmt, ...) {
    va_list ap; va_start(ap, fmt);
    if (g_nlines < 64) vsnprintf(g_lines[g_nlines++], sizeof g_lines[0], fmt, ap);
    va_end(ap);
}
static int count(const char *needle) { int c = 0; for (int i = 0; i < g_nlines; i++) if (strstr(g_lines[i], needle)) c++; return c; }
static void reset(int state) { atomic_store(&g_sk_trace_state, state); g_nlines = 0; }

int main(void) {
    // Off by default, and "0" is off: the same calls log nothing and return what they always did.
    unsetenv("DM_NET_TRACE"); reset(-1);
    assert(h_nifm_Available() == 0 && dm_sk_socket(2, 1, 0) == -1 && g_nlines == 0);
    setenv("DM_NET_TRACE", "0", 1); reset(-1);
    assert(h_nifm_Available() == 0 && g_nlines == 0);

    // On: a line names the call site and what the game asked.
    setenv("DM_NET_TRACE", "1", 1); reset(-1);
    assert(h_nifm_Available() == 0);
    assert(g_nlines == 1 && strstr(g_lines[0], "net: h_nifm_Available #1: nifm::IsNetworkAvailable"));
    assert(h_nifm_Initialize() == 0); h_nifm_Submit(); h_nifm_Cancel();
    assert(count("nifm::Initialize") == 1 && count("nifm::SubmitNetworkRequest") == 1 && count("nifm::CancelNetworkRequest") == 1);
    uint32_t ip = 7; assert(h_nifm_GetIp(&ip) != 0 && ip == 0 && count("GetCurrentPrimaryIpAddress") == 1);

    // A TCP socket, which the transport does not implement, is what the trace exists to reveal: family, type, protocol, and that it is unsupported.
    assert(dm_sk_socket(2, 1, 6) == -1);
    assert(count("socket(family=2, type=1, protocol=6) -> unsupported") == 1);
    int s = dm_sk_socket(2, 2, 17); assert(s >= 0);
    assert(count("socket(family=2, type=2, protocol=17)") == 1 && count("protocol=17) -> unsupported") == 0);

    uint8_t any[16] = {16, 2, 0, 0, 0, 0, 0, 0}, peer[16] = {16, 2, 0x1f, 0x90, 127, 0, 0, 1};   // 0.0.0.0:0 and 127.0.0.1:8080
    assert(dm_sk_bind(s, any, 16) == 0 && count("bind(fd=") == 1 && count("0.0.0.0:0") == 1);
    assert(dm_sk_sendto(s, "x", 1, 0, peer, 16) == 1 && count("1 bytes, 127.0.0.1:8080") == 1);
    assert(dm_sk_connect(s, peer, 16) == 0 && count("connect(fd=") == 1);
    assert(h_sk_Close(s) == 0);

    // Host names the game resolves or hands to ssl reach the log; the calls still fail as before.
    void *res = (void *)1;
    assert(h_sk_GetAddrInfo("example.invalid", "443", NULL, &res) == 4 && res == NULL);
    assert(count("GetAddrInfo(host=example.invalid, service=443) -> EAI_FAIL") == 1);
    assert(h_sk_GetHostEnt("example.invalid", NULL, 0) == NULL && count("GetHostEntByName(example.invalid)") == 1);
    assert(h_ssl_CnHost(NULL, "example.invalid", 15) != 0 && count("SetHostName(example.invalid)") == 1);

    // A polled call stays cheap: calls 1..8, then 16, 32, 64, 128, 256, 512.
    reset(1);
    for (int i = 0; i < 1000; i++) h_nifm_OnHold();
    assert(g_nlines == 14);

    puts("ok t_net_trace");
    return 0;
}
