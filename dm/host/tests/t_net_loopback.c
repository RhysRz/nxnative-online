// POSIX UDP transport self-test: virtual descriptors, host loopback delivery, polling and lifecycle.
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

static void address(uint8_t out[16], uint32_t ip, unsigned port) {
    uint8_t b[16] = {16, 2, (uint8_t)(port >> 8), (uint8_t)port, (uint8_t)(ip >> 24), (uint8_t)(ip >> 16), (uint8_t)(ip >> 8), (uint8_t)ip};
    memcpy(out, b, sizeof b);
}
static unsigned port_of(const uint8_t a[16]) { return (unsigned)a[2] << 8 | a[3]; }
static int bound(uint32_t ip, uint8_t a[16]) {
    int s = h_nsk_Socket(2, 2, 17); assert(s >= 0);
    address(a, ip, 0);
    assert(h_nsk_Bind(s, a, 16) == 0);
    unsigned n = 16;
    assert(h_nsk_GetSockName(s, a, &n) == 0 && n == 16 && port_of(a));
    return s;
}
typedef struct { int fd; _Atomic int entered; long result; int error; } wait_arg;
static void *receiver(void *p) {
    wait_arg *a = p; char data[16];
    atomic_store(&a->entered, 1);
    a->result = h_sk_Recv(a->fd, data, sizeof data, 0);
    a->error = h_sk_GetLastError();
    return NULL;
}
static void *delayed_sender(void *p) {
    uint8_t *dest = p;
    dm_guest_sleep_ns(20000000);
    int s = h_nsk_Socket(2, 2, 17); assert(s >= 0);
    assert(dm_sk_sendto(s, "wake", 4, 0, dest, 16) == 4);
    assert(h_sk_Close(s) == 0);
    return NULL;
}

int main(void) {
    uint8_t a[16], b[16], from[16], remote[16], peer[16];
    char data[64] = {0}; unsigned n;
    int event = h_sk_EventFd(0, 6); assert(event == 0);
    int self = bound(0, a); assert(self == 1);
    int other = bound(0x7f000001, b); assert(other == 2);
    // Use the loopback route to reach the wildcard-bound sender itself.
    address(a, 0x7f000001, port_of(a));

    // Two independent guest UDP descriptors exchange a real host-loopback datagram.
    assert(dm_sk_sendto(self, "hello", 5, 0, b, 16) == 5);
    n = sizeof from;
    assert(h_sk_RecvFrom(other, data, sizeof data, 0, from, &n) == 5 && !memcmp(data, "hello", 5));
    assert(n == 16 && from[4] == 127 && from[7] == 1 && port_of(from) == port_of(a));
    assert(h_sk_Recv(other, data, sizeof data, SK_MSG_DONTWAIT) == -1 && h_sk_GetLastError() == SK_EAGAIN);

    // Datagram boundaries and MSG_PEEK are preserved by the host-socket receive pump.
    assert(dm_sk_sendto(self, "abcdef", 6, 0, b, 16) == 6);
    assert(h_sk_Recv(other, data, 2, SK_MSG_PEEK) == 2 && !memcmp(data, "ab", 2));
    assert(h_sk_Recv(other, data, 3, 0) == 3 && !memcmp(data, "abc", 3));
    assert(h_sk_Recv(other, data, sizeof data, SK_MSG_DONTWAIT) == -1 && h_sk_GetLastError() == SK_EAGAIN);
    assert(dm_sk_sendto(self, NULL, 0, 0, b, 16) == 0);
    sk_pollfd pollfd = {other, SK_POLLIN, 0};
    assert(h_sk_Poll(&pollfd, 1, 1000) == 1 && pollfd.revents == SK_POLLIN);
    assert(h_sk_Recv(other, data, sizeof data, 0) == 0);

    // Connected UDP uses the kernel's peer filtering and the guest descriptor flags remain virtual.
    assert(h_nsk_Connect(self, b, 16) == 0 && h_nsk_Connect(other, a, 16) == 0);
    assert(h_nsk_Send(self, "peer", 4, 0) == 4);
    assert(h_sk_Recv(other, data, sizeof data, 0) == 4 && !memcmp(data, "peer", 4));
    assert(h_nsk_Fcntl(other, 4, SK_NONBLOCK) == 0 && h_nsk_Fcntl(other, 3, 0) == SK_NONBLOCK);
    assert(h_nsk_Recv(other, data, sizeof data, 0) == -1 && h_sk_GetLastError() == SK_EAGAIN);
    n = 16; assert(h_nsk_GetPeerName(other, peer, &n) == 0 && !memcmp(peer, a, 16));

    // A connected UDP socket can name an external peer without sending a packet; DNS/TLS/NIFM are separate layers.
    address(remote, 0x08080808, 53);
    assert(h_nsk_Connect(self, remote, 16) == 0);
    n = 16; assert(h_nsk_GetPeerName(self, peer, &n) == 0 && !memcmp(peer, remote, 16));
    assert(h_nsk_Connect(self, b, 16) == 0);

    // Poll wakes when a datagram arrives after the wait begins; disconnect removes the kernel peer filter.
    uint8_t unspec[16] = {0};
    assert(h_nsk_Connect(other, unspec, 16) == 0);
    pthread_t thread;
    assert(pthread_create(&thread, NULL, delayed_sender, b) == 0);
    assert(h_sk_Poll(&pollfd, 1, 1000) == 1 && pollfd.revents == SK_POLLIN);
    pthread_join(thread, NULL);

    // Poll and Select observe UDP and EventFd together.
    assert(h_sk_EventFdWrite(event, 1) == 0);
    uint64_t rs[16] = {0}; rs[0] = (1ull << event) | (1ull << other);
    int64_t zero[2] = {0, 0};
    assert(h_sk_Select(other + 1, rs, NULL, NULL, zero) == 2);
    assert(rs[0] == ((1ull << event) | (1ull << other)));
    assert(h_sk_Recv(other, data, sizeof data, 0) == 4 && !memcmp(data, "wake", 4));
    unsigned long count; assert(h_sk_EventFdRead(event, &count) == 0 && count == 1);

    // Host UDP queue pressure remains bounded; kernel drops are allowed, but the guest queue never exceeds its limit.
    for (unsigned i = 0; i < SK_PACKET_MAX + 10; i++) assert(dm_sk_sendto(self, "q", 1, 0, b, 16) == 1);
    dm_guest_sleep_ns(100000000);
    unsigned received = 0;
    while (h_sk_Recv(other, data, sizeof data, SK_MSG_DONTWAIT) >= 0) received++;
    assert(received > 0 && received <= SK_PACKET_MAX);

    // A close wakes a blocked receive with EBADF even when the virtual descriptor number is immediately reused.
    // other was switched to nonblocking by F_SETFL above, so a recv would return EAGAIN at once. Restore blocking mode first.
    assert(h_nsk_Fcntl(other, 4, 0) == 0 && h_nsk_Fcntl(other, 3, 0) == 0);
    wait_arg arg = {.fd = other};
    assert(pthread_create(&thread, NULL, receiver, &arg) == 0);
    while (!atomic_load(&arg.entered)) dm_guest_sleep_ns(1000000);
    dm_guest_sleep_ns(20000000);
    assert(h_sk_Close(other) == 0);
    int reused = h_nsk_Socket(2, 2, 17); assert(reused == other);
    pthread_join(thread, NULL);
    if (!(arg.result == -1 && arg.error == SK_EBADF)) fprintf(stderr, "blocked recv woken by close: result=%ld error=%d (expected -1/%d)\n", arg.result, arg.error, (int)SK_EBADF);
    assert(arg.result == -1 && arg.error == SK_EBADF);

    // Receive timeout, unsupported socket options, and unsupported families/types retain Horizon error semantics.
    int64_t timeout[2] = {0, 20000};
    assert(h_nsk_SetSockOpt(reused, 0xffff, 0x1006, timeout, sizeof timeout) == 0);
    uint64_t start = guest_ns();
    assert(h_sk_Recv(reused, data, sizeof data, 0) == -1 && h_sk_GetLastError() == SK_EAGAIN && guest_ns() - start >= 15000000);
    int v = 1; assert(h_nsk_SetSockOpt(reused, 0xffff, 0x12345, &v, sizeof v) == -1);
    assert(h_nsk_Socket(2, 1, 0) == -1 && h_nsk_Socket(10, 2, 0) == -1);
    assert(h_sk_Close(reused) == 0 && h_sk_Close(self) == 0 && h_sk_Close(event) == 0);

    puts("ok t_net_loopback");
    return 0;
}
