/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * Point-to-point AWDL link check. No files, identities or services are
 * exchanged. This measures verified TCP delivery, not AirDrop itself.
 */
#include <Network/Network.h>
#include <arpa/inet.h>
#include <dispatch/dispatch.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

enum { blockBytes = 65536, maxPending = 8 };
static nw_connection_t connection;
static nw_listener_t listener;
static dispatch_queue_t queue;
static struct sockaddr_in6 local, remote;
static size_t bytes, total, queued;
static bool sending, active;
static uint64_t first, started, acknowledged;
static const uint8_t ack = 1;
static bool report, collecting;
static unsigned waits;
static uint64_t attached;
static nw_data_transfer_report_t transfer;
static nw_connection_state_t lastState;
static nw_listener_state_t listenerState;
static int waitDomain, waitCode;

static uint64_t now(void) { return clock_gettime_nsec_np(CLOCK_MONOTONIC_RAW); }

static unsigned number(const char *s, unsigned limit)
{
    unsigned n = 0;
    while (*s) {
        if (*s < '0' || *s > '9') return 0;
        n = 10u * n + (unsigned)(*s++ - '0');
        if (n > limit) return 0;
    }
    return n;
}

static bool address(struct sockaddr_in6 *a, const char *s, unsigned port)
{
    *a = (struct sockaddr_in6){.sin6_family = AF_INET6, .sin6_len = sizeof(*a), .sin6_port = htons(port),
                              .sin6_scope_id = if_nametoindex("awdl0")};
    return a->sin6_scope_id && inet_pton(AF_INET6, s, &a->sin6_addr) == 1 && IN6_IS_ADDR_LINKLOCAL(&a->sin6_addr);
}

static bool match(const struct sockaddr *p, const struct sockaddr_in6 *expected)
{
    if (!p || p->sa_family != AF_INET6 || p->sa_len < sizeof(*expected)) return false;
    const struct sockaddr_in6 *a = (const void *)p;
    return IN6_ARE_ADDR_EQUAL(&a->sin6_addr, &expected->sin6_addr)
        && (!a->sin6_scope_id || a->sin6_scope_id == expected->sin6_scope_id);
}

static bool paired(void)
{
    struct ifaddrs *list = NULL;
    if (getifaddrs(&list) != 0) return false;
    bool ours = false, loop = false;
    for (struct ifaddrs *i = list; i; i = i->ifa_next) {
        if (!strcmp(i->ifa_name, "awdl0") && match(i->ifa_addr, &local)) ours = true;
        if (match(i->ifa_addr, &remote)) loop = true;
    }
    freeifaddrs(list);
    return ours && !loop;
}

static bool endpoint(nw_endpoint_t ep, const struct sockaddr_in6 *expected)
{
    if (!ep) return false;
    bool ok = match(nw_endpoint_get_address(ep), expected);
    nw_release(ep);
    return ok;
}

static bool checked(nw_path_t path)
{
    if (!path || !endpoint(nw_path_copy_effective_local_endpoint(path), &local) ||
        !endpoint(nw_path_copy_effective_remote_endpoint(path), &remote)) return false;
    __block bool peer = false;
    nw_path_enumerate_interfaces(path, ^bool(nw_interface_t i) {
        if (nw_interface_get_index(i) == local.sin6_scope_id) peer = true;
        return true;
    });
    return peer;
}

static bool pathOK(void)
{
    nw_path_t path = nw_connection_copy_current_path(connection);
    bool ok = checked(path);
    if (path) nw_release(path);
    return ok;
}

// Request only timing and counts for this probe. Do not log the
// endpoints or change the measured interval to include collection.
static void establishment(nw_connection_t c)
{
    const uint64_t ready = now();
    printf("connection client=%d attach_ms=%.3f ready_ms=%.3f waits=%u\n",
           !listener, (attached - started) * 1.e-6, (ready - attached) * 1.e-6, waits);
    nw_connection_access_establishment_report(c, queue, ^(nw_establishment_report_t r) {
        if (!r) { puts("establishment unavailable"); return; }
        __block uint64_t handshake = 0, rtt = 0;
        __block unsigned tcp = 0;
        nw_protocol_definition_t def = nw_protocol_copy_tcp_definition();
        if (def) {
            nw_establishment_report_enumerate_protocols(r, ^bool(nw_protocol_definition_t p, uint64_t ms, uint64_t latency) {
                if (nw_protocol_definition_is_equal(p, def)) {
                    ++tcp;
                    handshake = ms;
                    rtt = latency;
                }
                return true;
            });
            nw_release(def);
        }
        printf("establishment ms=%llu delay_ms=%llu previous=%u tcp=%u handshake_ms=%llu rtt_ms=%llu\n",
               (unsigned long long)nw_establishment_report_get_duration_milliseconds(r),
               (unsigned long long)nw_establishment_report_get_attempt_started_after_milliseconds(r),
               (unsigned)nw_establishment_report_get_previous_attempt_count(r), tcp,
               (unsigned long long)handshake, (unsigned long long)rtt);
    });
}

static void statistics(nw_data_transfer_report_t r)
{
    if (nw_data_transfer_report_get_state(r) != nw_data_transfer_report_state_collected ||
        !nw_data_transfer_report_get_path_count(r)) {
        puts("transport unavailable");
        return;
    }
    const uint32_t paths = NW_ALL_PATHS;
    printf("transport paths=%u ms=%llu sent=%llu received=%llu retrans=%llu duplicate=%llu unordered=%llu srtt_ms=%llu min_ms=%llu\n",
           (unsigned)nw_data_transfer_report_get_path_count(r),
           (unsigned long long)nw_data_transfer_report_get_duration_milliseconds(r),
           (unsigned long long)nw_data_transfer_report_get_sent_transport_byte_count(r, paths),
           (unsigned long long)nw_data_transfer_report_get_received_transport_byte_count(r, paths),
           (unsigned long long)nw_data_transfer_report_get_sent_transport_retransmitted_byte_count(r, paths),
           (unsigned long long)nw_data_transfer_report_get_received_transport_duplicate_byte_count(r, paths),
           (unsigned long long)nw_data_transfer_report_get_received_transport_out_of_order_byte_count(r, paths),
           (unsigned long long)nw_data_transfer_report_get_transport_smoothed_rtt_milliseconds(r, paths),
           (unsigned long long)nw_data_transfer_report_get_transport_minimum_rtt_milliseconds(r, paths));
}

static void result(int status, const char *key, nw_error_t err)
{
    if (collecting) return;
    uint64_t end = now();
    uint64_t measured = acknowledged ? acknowledged : end;
    double seconds = (first && measured > first) ? (measured - first) * 1.e-9 : 0;
    if (status && report) {
        // A timeout can precede TCP entirely. Keep the system reason
        // and the interface match, never endpoint addresses or names.
        nw_path_t path = connection ? nw_connection_copy_current_path(connection) : NULL;
        printf("failure client=%d listener=%u state=%u active=%d waits=%u domain=%d code=%d "
               "path=%u reason=%u matched=%d\n",
               !listener, (unsigned)listenerState, (unsigned)lastState, active, waits,
               waitDomain, waitCode, path ? (unsigned)nw_path_get_status(path) : 0,
               path ? (unsigned)nw_path_get_unsatisfied_reason(path) : 0, checked(path));
        if (path) nw_release(path);
    }
    printf("%s event=%s code=%d elapsed=%.3f bytes=%zu total=%zu data_s=%.4f Mbps=%.3f close_ms=%.3f\n",
           sending ? "TX" : "RX", key, err ? nw_error_get_error_code(err) : status,
           (end - started) * 1.e-9, bytes, total, seconds,
           (!status && seconds > 0) ? 8.e-6 * bytes / seconds : 0, (end - measured) * 1.e-6);
    if (!status && transfer) {
        collecting = true;
        nw_data_transfer_report_collect(transfer, queue, ^(nw_data_transfer_report_t r) {
            statistics(r);
            nw_release(transfer);
            exit(0);
        });
        dispatch_after(dispatch_time(DISPATCH_TIME_NOW, NSEC_PER_SEC), queue, ^{
            puts("transport unavailable");
            exit(0);
        });
        return;
    }
    exit(status);
}

// Generate position-specific synthetic data. A lost or repeated 64 KiB
// block must fail just like a flipped byte.
static uint8_t value(size_t offset)
{
    uint32_t x = (uint32_t)offset;
    x = (x ^ (x >> 16)) * 0x7feb352du;
    x = (x ^ (x >> 15)) * 0x846ca68bu;
    return (uint8_t)(x ^ (x >> 16));
}

// A Network.framework send completion means the stack processed the
// data. Exiting at that point can reset the connection before the sender
// has received our receipt. The sender now half-closes after reading it.
// Each side waits for EOF and rejects extra data before reporting success.
static void finishWrite(void);
static void awaitEnd(void)
{
    nw_connection_receive(connection, 1, 1, ^(dispatch_data_t data, nw_content_context_t ctx,
                                              bool end, nw_error_t err) {
        (void)ctx;
        if (err) result(3, "close-error", err);
        if (data && dispatch_data_get_size(data)) result(4, "extra-bytes", NULL);
        if (!end) { awaitEnd(); return; }
        if (sending) result(0, "acknowledged", NULL);
        else finishWrite();
    });
}

static void finishWrite(void)
{
    nw_connection_send(connection, NULL, NW_CONNECTION_FINAL_MESSAGE_CONTEXT, true, ^(nw_error_t err) {
        if (err) result(3, "finish-error", err);
        if (sending) awaitEnd();
        else result(0, "verified", NULL);
    });
}

static void receive(void)
{
    nw_connection_receive(connection, 1, 262144, ^(dispatch_data_t d, nw_content_context_t ctx,
                                                  bool end, nw_error_t e) {
        (void)ctx;
        if (d && dispatch_data_get_size(d)) {
            if (!first) first = now();
            dispatch_data_apply(d, ^bool(dispatch_data_t r, size_t offset, const void *raw, size_t len) {
                (void)r;
                (void)offset;
                const uint8_t *v = raw;
                if (len > total - bytes) result(4, "extra-bytes", NULL);
                for (size_t i = 0; i < len; ++i)
                    if (v[i] != value(bytes + i)) result(4, "data-error", NULL);
                bytes += len;
                return true;
            });
        }
        if (e) result(3, "receive-error", e);
        if (bytes == total) {
            if (!pathOK()) result(5, "path-change", NULL);
            dispatch_data_t response = dispatch_data_create(&ack, 1, queue, ^{});
            if (end) result(3, "premature-close", NULL);
            nw_connection_send(connection, response, NW_CONNECTION_DEFAULT_MESSAGE_CONTEXT, true,
                               ^(nw_error_t err) {
                if (err) result(3, "ack-error", err);
                acknowledged = now();
                awaitEnd();
            });
            dispatch_release(response);
        } else if (end) result(3, "early-end", NULL);
        else receive();
    });
}

static void awaitReceipt(void)
{
    nw_connection_receive(connection, 1, 1, ^(dispatch_data_t d, nw_content_context_t ctx,
                                             bool end, nw_error_t e) {
        (void)ctx;
        if (end) result(3, "premature-close", e);
        if (e || !d || dispatch_data_get_size(d) != 1) result(3, "ack-failed", e);
        const void *p = NULL;
        size_t n = 0;
        dispatch_data_t mapping = dispatch_data_create_map(d, &p, &n);
        if (!mapping || n != 1 || !p || *(const uint8_t *)p != ack) result(4, "bad-ack", NULL);
        dispatch_release(mapping);
        if (!pathOK()) result(5, "path-change", NULL);
        acknowledged = now();
        finishWrite();
    });
}

static void sendMore(void)
{
    if (queued == total) return;
    uint8_t *data = malloc(blockBytes);
    if (!data) result(3, "no-memory", NULL);
    for (unsigned i = 0; i < blockBytes; ++i) data[i] = value(queued + i);
    queued += blockBytes;
    dispatch_data_t payload = dispatch_data_create(data, blockBytes, queue, DISPATCH_DATA_DESTRUCTOR_FREE);
    nw_connection_send(connection, payload, NW_CONNECTION_DEFAULT_MESSAGE_CONTEXT, true, ^(nw_error_t e) {
        if (e) result(3, "send-error", e);
        bytes += blockBytes;
        if (bytes == total) awaitReceipt();
        else sendMore();
    });
    dispatch_release(payload);
}

static void attach(nw_connection_t c)
{
    if (!c) result(3, "no-connection", NULL);
    connection = c;
    if (report) {
        attached = now();
        transfer = nw_connection_create_new_data_transfer_report(c);
        if (!transfer) puts("transport unavailable");
    }
    nw_connection_set_queue(c, queue);
    nw_connection_set_path_changed_handler(c, ^(nw_path_t path) {
        if (active && !checked(path)) result(5, "path-change", NULL);
    });
    nw_connection_set_state_changed_handler(c, ^(nw_connection_state_t state, nw_error_t error) {
        lastState = state;
        if (state == nw_connection_state_failed) result(3, "failed", error);
        if (state == nw_connection_state_waiting) {
            ++waits;
            if (error) {
                waitDomain = (int)nw_error_get_error_domain(error);
                waitCode = nw_error_get_error_code(error);
            }
        }
        if (state == nw_connection_state_waiting && active) result(5, "disconnected", error);
        if (state != nw_connection_state_ready || active) return;
        if (!pathOK()) result(5, "unexpected-path", NULL);
        active = true;
        puts("ready awdl0");
        if (report) establishment(c);
        if (sending) {
            first = now();
            for (int i = 0; i < maxPending; ++i) sendMore();
        } else receive();
    });
    nw_connection_start(c);
}

int main(int argc, char **argv)
{
    if ((argc != 6 && argc != 7) || (strcmp(argv[1], "tx") && strcmp(argv[1], "rx") &&
                      strcmp(argv[1], "serve") && strcmp(argv[1], "get"))) {
        fputs("usage: piano-awdl-check tx|rx|serve|get localIPv6 peerIPv6 port MiB [mss-bytes]\n", stderr);
        return 2;
    }
    bool client = !strcmp(argv[1], "tx") || !strcmp(argv[1], "get");
    const char *stats = getenv("PIANO_AWDL_CHECK_REPORT");
    if (stats && strcmp(stats, "1")) return 2;
    report = stats != NULL;
    sending = !strcmp(argv[1], "tx") || !strcmp(argv[1], "serve");
    unsigned port = number(argv[4], 65535), mib = number(argv[5], 128);
    // Per-connection request for packet-size comparisons. Check the observed
    // data-frame counts as well. The stack may clamp the requested value.
    unsigned mss = argc == 7 ? number(argv[6], 1424) : 0;
    if (argc == 7 && mss < 512) return 2;
    unsigned limit = mib < 16 ? 32 : 28 + mib * 2;
    const char *extra = getenv("PIANO_AWDL_CHECK_TIMEOUT");
    if (extra) {
        unsigned seconds = number(extra, 300);
        if (seconds < limit) return 2;
        limit = seconds;
    }
    if (port < 49152 || !mib || !address(&local, argv[2], client ? 0 : port) ||
        !address(&remote, argv[3], client ? port : 0) || !paired()) return 2;
    setbuf(stdout, NULL);
    total = mib * 1048576u;
    queue = dispatch_get_main_queue();
    if (mss) printf("requested_mss=%u\n", mss);
    if (extra) printf("timeout_s=%u\n", limit);
    started = now();
    nw_parameters_t p = nw_parameters_create_secure_tcp(NW_PARAMETERS_DISABLE_PROTOCOL,
        ^(nw_protocol_options_t options) {
            nw_tcp_options_set_no_delay(options, true);
            if (mss) nw_tcp_options_set_maximum_segment_size(options, mss);
        });
    nw_parameters_set_include_peer_to_peer(p, true);
    nw_endpoint_t bind = nw_endpoint_create_address((const void *)&local);
    nw_parameters_set_local_endpoint(p, bind);
    nw_release(bind);
    if (client) {
        nw_endpoint_t dest = nw_endpoint_create_address((const void *)&remote);
        attach(nw_connection_create(dest, p));
        nw_release(dest);
    } else {
        listener = nw_listener_create(p);
        if (!listener) result(2, "listen-error", NULL);
        nw_listener_set_queue(listener, queue);
        nw_listener_set_new_connection_handler(listener, ^(nw_connection_t c) {
            if (connection || !endpoint(nw_connection_copy_endpoint(c), &remote)) {
                nw_connection_cancel(c);
                return;
            }
            nw_retain(c);
            attach(c);
        });
        nw_listener_set_state_changed_handler(listener, ^(nw_listener_state_t state, nw_error_t e) {
            listenerState = state;
            if (state == nw_listener_state_failed) result(2, "listener-failed", e);
            if (state == nw_listener_state_ready) puts("listening awdl0");
        });
        nw_listener_start(listener);
    }
    nw_release(p);
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, limit * NSEC_PER_SEC), queue, ^{ result(6, "timeout", NULL); });
    dispatch_main();
}
