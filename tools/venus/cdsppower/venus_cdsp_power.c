/* SPDX-License-Identifier: Apache-2.0 */
/* Venus' signed Lahaina sysmondomain 1.0 service, using normal FastRPC. */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include <linux/venus_cdsp_stats.h>

#define RELAY_PATH "/dev/venus_cdsp_stats"
#define SYSMON_URI "file:///libsysmondomain_skel.so?sysmondomain_skel_handle_invoke&_modver=1.0&_dom=cdsp"
#define SYSMON_PAYLOAD_BYTES 0x448

struct remote_buffer {
	void *data;
	size_t length;
};

typedef int (*rpc_open_fn)(const char *, uint64_t *);
typedef int (*rpc_invoke_fn)(uint64_t, uint32_t, struct remote_buffer *);
typedef int (*rpc_close_fn)(uint64_t);

_Static_assert(sizeof(struct venus_cdsp_stats_reply) == 112, "kernel relay ABI");

static int decode_residency(const uint8_t *raw, struct venus_cdsp_stats_reply *reply)
{
	uint32_t count;

	/* Verified compatible with the vendor sysmon_getpowerstats decoder. */
	memcpy(&count, raw + 0xa0, sizeof(count));
	if (!count || count > VENUS_CDSP_STATS_LEVELS)
		return -ENODATA;
	for (uint32_t i = 0; i < count; ++i) {
		uint32_t khz;
		uint64_t active;
		memcpy(&khz, raw + 4 * i, sizeof(khz));
		memcpy(&active, raw + 0x30 + 8 * i, sizeof(active));
		if (!khz || khz > 10000000 || (i && khz <= reply->freq_khz[i - 1]) ||
		    active / 1000000 > UINT32_MAX)
			return -ENODATA;
		reply->freq_khz[i] = khz;
		reply->active_us[i] = active;
	}
	reply->count = count;
	return 0;
}

static int sample_residency(struct venus_cdsp_stats_reply *reply)
{
	uint8_t raw[SYSMON_PAYLOAD_BYTES] = {};
	uint32_t request[] = {35, sizeof(raw), 0}; /* Extended method 35, clear=0. */
	struct remote_buffer args[] = {{request, sizeof(request)}, {raw, sizeof(raw)}};
	uint64_t handle;
	void *library = dlopen("/vendor/lib64/libcdsprpc.so", RTLD_NOW | RTLD_LOCAL);

	if (!library)
		return -EIO;
	rpc_open_fn open_handle = (rpc_open_fn)dlsym(library, "remote_handle64_open");
	rpc_invoke_fn invoke = (rpc_invoke_fn)dlsym(library, "remote_handle64_invoke");
	rpc_close_fn close_handle = (rpc_close_fn)dlsym(library, "remote_handle64_close");
	if (!open_handle || !invoke || !close_handle || open_handle(SYSMON_URI, &handle))
		return -EIO;
	int rc = invoke(handle, UINT32_C(0x1f010100), args);
	int close_rc = close_handle(handle);
	if (rc || close_rc)
		return -EIO;
	return decode_residency(raw, reply);
}

static volatile sig_atomic_t child_alive;

static void reap_child(int signal_number)
{
	int saved_errno = errno;
	(void)signal_number;
	while (waitpid(-1, NULL, WNOHANG) > 0)
		child_alive = 0;
	errno = saved_errno;
}

static int64_t monotonic_ms(void)
{
	struct timespec ts;
	if (clock_gettime(CLOCK_MONOTONIC, &ts))
		return -1;
	return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static int query(int relay, struct venus_cdsp_stats_reply *reply)
{
	struct venus_cdsp_stats_reply sample = *reply;
	int pipes[2];

	if (child_alive)
		return -ETIMEDOUT;
	if (pipe2(pipes, O_CLOEXEC))
		return -EIO;
	/* Only one worker exists. A child in an uninterruptible firmware call
	 * cannot accumulate workers, and ordinary child exit drops all RPC fds.
	 */
	child_alive = 1;
	pid_t child = fork();
	if (child == 0) {
		close(pipes[0]);
		close(relay);
		alarm(2);
		sample.status = sample_residency(&sample);
		ssize_t written = write(pipes[1], &sample, sizeof(sample));
		_exit(written == sizeof(sample) ? 0 : 1);
	}
	close(pipes[1]);
	if (child < 0) {
		child_alive = 0;
		close(pipes[0]);
		return -EIO;
	}

	struct pollfd pfd = {.fd = pipes[0], .events = POLLIN};
	int64_t now = monotonic_ms(), deadline = now + 2300;
	int rc = -EIO;
	while (now >= 0 && now < deadline) {
		int ready = poll(&pfd, 1, (int)(deadline - now));
		if (ready > 0) {
			ssize_t got = read(pipes[0], &sample, sizeof(sample));
			if (got == sizeof(sample)) {
				*reply = sample;
				rc = sample.status;
				break;
			}
			if (got >= 0 || errno != EINTR)
				break;
		} else if (ready == 0) {
			rc = -ETIMEDOUT;
			break;
		} else if (errno != EINTR) {
			break;
		}
		now = monotonic_ms();
		if (now >= deadline)
			rc = -ETIMEDOUT;
	}
	close(pipes[0]);
	return rc;
}

int main(void)
{
	struct sigaction sa = {.sa_handler = reap_child, .sa_flags = SA_NOCLDSTOP};
	int relay;

	sigemptyset(&sa.sa_mask);
	if (sigaction(SIGCHLD, &sa, NULL))
		return 1;
	relay = open(RELAY_PATH, O_RDWR | O_CLOEXEC);
	if (relay < 0) {
		perror(RELAY_PATH);
		return 1;
	}
	for (;;) {
		struct venus_cdsp_stats_reply reply = {.version = VENUS_CDSP_STATS_VERSION};
		ssize_t n = read(relay, &reply.token, sizeof(reply.token));
		if (n < 0 && errno == EINTR)
			continue;
		if (n != sizeof(reply.token))
			return 1;
		reply.status = query(relay, &reply);
		do {
			n = write(relay, &reply, sizeof(reply));
		} while (n < 0 && errno == EINTR);
		if (n < 0 && errno == ESTALE)
			continue;
		if (n != sizeof(reply))
			return 1;
	}
}
