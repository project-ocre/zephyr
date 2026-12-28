/*
 * Copyright (c) 2019 Linaro Limited
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <zephyr/logging/log.h>
LOG_MODULE_REGISTER(net_test, CONFIG_NET_SOCKETS_LOG_LEVEL);

#include <stdio.h>
#include <zephyr/ztest_assert.h>

#include <zephyr/net/net_if.h>
#include <zephyr/net/socket.h>
#include <zephyr/sys/fdtable.h>

#include "../../socket_helpers.h"

#define BUF_AND_SIZE(buf) buf, sizeof(buf) - 1
#define STRLEN(buf) (sizeof(buf) - 1)

#define TEST_STR_SMALL "test"

#define MY_IPV6_ADDR "::1"

#define ANY_PORT 0
#define SERVER_PORT 4242
#define CLIENT_PORT 9898

/* On QEMU, poll() which waits takes +10ms from the requested time. */
#define FUZZ 10

#define TCP_TEARDOWN_TIMEOUT K_SECONDS(3)

ZTEST(net_socket_poll, test_poll)
{
	int res;
	int c_sock;
	int s_sock;
	int c_sock_tcp;
	int s_sock_tcp;
	struct net_sockaddr_in6 c_addr;
	struct net_sockaddr_in6 s_addr;
	struct zsock_pollfd pollfds[2];
	struct zsock_pollfd pollout[1];
	uint32_t tstamp;
	ssize_t len;
	char buf[10];

	prepare_sock_udp_v6(MY_IPV6_ADDR, CLIENT_PORT, &c_sock, &c_addr);
	prepare_sock_udp_v6(MY_IPV6_ADDR, SERVER_PORT, &s_sock, &s_addr);
	prepare_sock_tcp_v6(MY_IPV6_ADDR, CLIENT_PORT, &c_sock_tcp, &c_addr);
	prepare_sock_tcp_v6(MY_IPV6_ADDR, SERVER_PORT, &s_sock_tcp, &s_addr);

	res = zsock_bind(s_sock, (struct net_sockaddr *)&s_addr, sizeof(s_addr));
	zassert_equal(res, 0, "bind failed");

	res = zsock_connect(c_sock, (struct net_sockaddr *)&s_addr, sizeof(s_addr));
	zassert_equal(res, 0, "connect failed");

	memset(pollfds, 0, sizeof(pollfds));
	pollfds[0].fd = c_sock;
	pollfds[0].events = ZSOCK_POLLIN;
	pollfds[1].fd = s_sock;
	pollfds[1].events = ZSOCK_POLLIN;

	/* Poll non-ready fd's with timeout of 0 */
	tstamp = k_uptime_get_32();
	res = zsock_poll(pollfds, ARRAY_SIZE(pollfds), 0);
	zassert_true(k_uptime_get_32() - tstamp <= FUZZ, "");
	zassert_equal(res, 0, "");

	zassert_equal(pollfds[0].fd, c_sock, "");
	zassert_equal(pollfds[0].events, ZSOCK_POLLIN, "");
	zassert_equal(pollfds[0].revents, 0, "");
	zassert_equal(pollfds[1].fd, s_sock, "");
	zassert_equal(pollfds[1].events, ZSOCK_POLLIN, "");
	zassert_equal(pollfds[1].revents, 0, "");


	/* Poll non-ready fd's with timeout of 30 */
	tstamp = k_uptime_get_32();
	res = zsock_poll(pollfds, ARRAY_SIZE(pollfds), 30);
	tstamp = k_uptime_get_32() - tstamp;
	zassert_true(tstamp >= 30U && tstamp <= 30 + FUZZ * 2, "tstamp %d",
		     tstamp);
	zassert_equal(res, 0, "");

	/* Send pkt for s_sock and poll with timeout of 10 */
	len = zsock_send(c_sock, BUF_AND_SIZE(TEST_STR_SMALL), 0);
	zassert_equal(len, STRLEN(TEST_STR_SMALL), "invalid send len");

	tstamp = k_uptime_get_32();
	res = zsock_poll(pollfds, ARRAY_SIZE(pollfds), 30);
	tstamp = k_uptime_get_32() - tstamp;
	zassert_true(tstamp <= FUZZ, "");
	zassert_equal(res, 1, "");

	zassert_equal(pollfds[0].fd, c_sock, "");
	zassert_equal(pollfds[0].events, ZSOCK_POLLIN, "");
	zassert_equal(pollfds[0].revents, 0, "");
	zassert_equal(pollfds[1].fd, s_sock, "");
	zassert_equal(pollfds[1].events, ZSOCK_POLLIN, "");
	zassert_equal(pollfds[1].revents, ZSOCK_POLLIN, "");


	/* Recv pkt from s_sock and ensure no poll events happen */
	len = zsock_recv(s_sock, BUF_AND_SIZE(buf), 0);
	zassert_equal(len, STRLEN(TEST_STR_SMALL), "invalid recv len");

	tstamp = k_uptime_get_32();
	res = zsock_poll(pollfds, ARRAY_SIZE(pollfds), 0);
	zassert_true(k_uptime_get_32() - tstamp <= FUZZ, "");
	zassert_equal(res, 0, "");
	zassert_equal(pollfds[1].revents, 0, "");

	/* Make sure that POLLOUT does not wait if not really needed */
	memset(pollout, 0, sizeof(pollout));
	pollout[0].fd = c_sock;
	pollout[0].events = ZSOCK_POLLOUT;

	res = zsock_connect(c_sock, (const struct net_sockaddr *)&s_addr,
			    sizeof(s_addr));
	zassert_equal(res, 0, "");

	tstamp = k_uptime_get_32();
	res = zsock_poll(pollout, ARRAY_SIZE(pollout), 200);
	zassert_true(k_uptime_get_32() - tstamp < 100, "");
	zassert_equal(res, 1, "");
	zassert_equal(pollout[0].revents, ZSOCK_POLLOUT, "");

	/* First test that TCP POLLOUT will not wait if there is enough
	 * room in TCP window
	 */
	memset(pollout, 0, sizeof(pollout));
	pollout[0].fd = c_sock_tcp;
	pollout[0].events = ZSOCK_POLLOUT;

	res = zsock_bind(s_sock_tcp, (struct net_sockaddr *)&s_addr, sizeof(s_addr));
	zassert_equal(res, 0, "");
	res = zsock_listen(s_sock_tcp, 0);
	zassert_equal(res, 0, "");

	res = zsock_connect(c_sock_tcp, (const struct net_sockaddr *)&s_addr,
			    sizeof(s_addr));
	zassert_equal(res, 0, "");

	tstamp = k_uptime_get_32();
	res = zsock_poll(pollout, ARRAY_SIZE(pollout), 200);
	zassert_true(k_uptime_get_32() - tstamp < 100, "");
	zassert_equal(res, 1, "");
	zassert_equal(pollout[0].revents, ZSOCK_POLLOUT, "");

	res = zsock_close(c_sock_tcp);
	zassert_equal(res, 0, "close failed");

	res = zsock_close(s_sock_tcp);
	zassert_equal(res, 0, "close failed");

	/* Close one socket and ensure POLLNVAL happens */
	res = zsock_close(c_sock);
	zassert_equal(res, 0, "close failed");

	tstamp = k_uptime_get_32();
	res = zsock_poll(pollfds, ARRAY_SIZE(pollfds), 0);
	zassert_true(k_uptime_get_32() - tstamp <= FUZZ, "");
	zassert_equal(res, 1, "");
	zassert_equal(pollfds[0].revents, ZSOCK_POLLNVAL, "");
	zassert_equal(pollfds[1].revents, 0, "");

	res = zsock_close(s_sock);
	zassert_equal(res, 0, "close failed");

	k_sleep(TCP_TEARDOWN_TIMEOUT);
}

#define TEST_SNDBUF_SIZE CONFIG_NET_TCP_MAX_RECV_WINDOW_SIZE

ZTEST(net_socket_poll, test_pollout_tcp)
{
	int res;
	int c_sock;
	int s_sock;
	int new_sock;
	struct net_sockaddr_in6 c_addr;
	struct net_sockaddr_in6 s_addr;
	struct zsock_pollfd pollout[1];
	char buf[TEST_SNDBUF_SIZE] = { };

	prepare_sock_tcp_v6(MY_IPV6_ADDR, CLIENT_PORT, &c_sock, &c_addr);
	prepare_sock_tcp_v6(MY_IPV6_ADDR, SERVER_PORT, &s_sock, &s_addr);

	res = zsock_bind(s_sock, (struct net_sockaddr *)&s_addr, sizeof(s_addr));
	zassert_equal(res, 0, "");
	res = zsock_listen(s_sock, 0);
	zassert_equal(res, 0, "");
	res = zsock_connect(c_sock, (const struct net_sockaddr *)&s_addr,
			    sizeof(s_addr));
	zassert_equal(res, 0, "");
	new_sock = zsock_accept(s_sock, NULL, NULL);
	zassert_true(new_sock >= 0, "");

	k_msleep(10);

	/* POLLOUT should be reported after connecting */
	memset(pollout, 0, sizeof(pollout));
	pollout[0].fd = c_sock;
	pollout[0].events = ZSOCK_POLLOUT;

	res = zsock_poll(pollout, ARRAY_SIZE(pollout), 10);
	zassert_equal(res, 1, "");
	zassert_equal(pollout[0].revents, ZSOCK_POLLOUT, "");

	/* POLLOUT should not be reported after filling the window */
	res = zsock_send(c_sock, buf, sizeof(buf), 0);
	zassert_equal(res, sizeof(buf), "");

	memset(pollout, 0, sizeof(pollout));
	pollout[0].fd = c_sock;
	pollout[0].events = ZSOCK_POLLOUT;

	res = zsock_poll(pollout, ARRAY_SIZE(pollout), 10);
	zassert_equal(res, 0, "%d", pollout[0].revents);
	zassert_equal(pollout[0].revents, 0, "");

	/* POLLOUT should be reported again after consuming the data server
	 * side.
	 */
	res = zsock_recv(new_sock, buf, sizeof(buf), 0);
	zassert_equal(res, sizeof(buf), "");

	memset(pollout, 0, sizeof(pollout));
	pollout[0].fd = c_sock;
	pollout[0].events = ZSOCK_POLLOUT;

	/* Wait longer this time to give TCP stack a chance to send ZWP. */
	res = zsock_poll(pollout, ARRAY_SIZE(pollout), 500);
	zassert_equal(res, 1, "");
	zassert_equal(pollout[0].revents, ZSOCK_POLLOUT, "");

	k_msleep(10);

	/* Finalize the test */
	res = zsock_close(c_sock);
	zassert_equal(res, 0, "close failed");
	res = zsock_close(s_sock);
	zassert_equal(res, 0, "close failed");
	res = zsock_close(new_sock);
	zassert_equal(res, 0, "close failed");
}

/* poll() prepares its descriptors one after the other, and only then begins to
 * wait. This descriptor runs an action while it is prepared. The socket before it
 * in the array has been checked at this time, so the action takes effect between
 * the check and the wait.
 */
struct window {
	void (*action)(int sock);
	int sock;
};

#define WINDOW_TIMEOUT_MS 2000
#define WINDOW_WAKE_MS    1000U
#define WINDOW_SETTLE_MS  50

static int window_ioctl(void *obj, unsigned int request, va_list args)
{
	struct window *window = obj;

	ARG_UNUSED(args);

	if (request == ZFD_IOCTL_POLL_PREPARE && window->action != NULL) {
		window->action(window->sock);
		window->action = NULL;
		/* Let the network stack deliver it */
		k_msleep(WINDOW_SETTLE_MS);
	}

	return 0;
}

static int window_close(void *obj, int fd)
{
	ARG_UNUSED(obj);
	ARG_UNUSED(fd);

	return 0;
}

static const struct fd_op_vtable window_vtable = {
	.close2 = window_close,
	.ioctl = window_ioctl,
};

/* Run the action on action_sock after poll() has checked sock */
static void poll_with_window(void (*action)(int sock), int action_sock, int sock, int revents)
{
	struct window window = {.action = action, .sock = action_sock};
	struct zsock_pollfd fds[2];
	uint32_t elapsed;
	int fd;
	int res;

	fd = zvfs_alloc_fd(&window, &window_vtable);
	zassert_true(fd >= 0);

	fds[0] = (struct zsock_pollfd){.fd = sock, .events = ZSOCK_POLLIN};
	fds[1] = (struct zsock_pollfd){.fd = fd, .events = ZSOCK_POLLIN};

	elapsed = k_uptime_get_32();
	res = zsock_poll(fds, ARRAY_SIZE(fds), WINDOW_TIMEOUT_MS);
	elapsed = k_uptime_get_32() - elapsed;

	zassert_ok(zsock_close(fd));
	zassert_equal(res, 1, "poll() returned %d", res);
	zassert_equal(fds[0].revents, revents, "revents 0x%x", fds[0].revents);
	zassert_true(elapsed < WINDOW_WAKE_MS, "poll() woke after %u ms", elapsed);
}

static struct net_sockaddr_in6 listen_addr;

/* The sockets of the running test, closed after it, also when it fails */
static int client = -1;
static int server = -1;
static int listener = -1;

static void close_sock(int *sock)
{
	if (*sock >= 0) {
		(void)zsock_close(*sock);
		*sock = -1;
	}
}

static void close_socks(void *fixture)
{
	ARG_UNUSED(fixture);

	if (client < 0 && server < 0 && listener < 0) {
		return;
	}

	close_sock(&client);
	close_sock(&server);
	close_sock(&listener);
	k_sleep(TCP_TEARDOWN_TIMEOUT);
}

static void open_listener(void)
{
	struct net_sockaddr_in6 addr;

	prepare_sock_tcp_v6(MY_IPV6_ADDR, ANY_PORT, &client, &addr);
	prepare_sock_tcp_v6(MY_IPV6_ADDR, SERVER_PORT, &listener, &listen_addr);
	zassert_ok(zsock_bind(listener, (struct net_sockaddr *)&listen_addr, sizeof(listen_addr)));
	zassert_ok(zsock_listen(listener, 1));
}

static void do_connect(int sock)
{
	zassert_ok(zsock_connect(sock, (struct net_sockaddr *)&listen_addr, sizeof(listen_addr)));
}

static void open_connection(void)
{
	open_listener();
	do_connect(client);
	server = zsock_accept(listener, NULL, NULL);
	zassert_true(server >= 0);
}

static void do_send(int sock)
{
	zassert_equal(zsock_send(sock, "x", 1, 0), 1);
}

static void do_recv(int sock)
{
	char byte;

	zassert_equal(zsock_recv(sock, &byte, 1, ZSOCK_MSG_DONTWAIT), 1);
}

static void do_shutdown(int sock)
{
	zassert_ok(zsock_shutdown(sock, ZSOCK_SHUT_RD));
}

static void do_close(int sock)
{
	zassert_ok(zsock_close(sock));
}

static void do_reset(int sock)
{
	struct net_linger linger = {.l_onoff = 1, .l_linger = 0};

	zassert_ok(
		zsock_setsockopt(sock, ZSOCK_SOL_SOCKET, ZSOCK_SO_LINGER, &linger, sizeof(linger)));
	zassert_ok(zsock_close(sock));
}

static void do_connect_refused(int sock)
{
	struct net_sockaddr_in6 addr = listen_addr;

	/* Nothing listens there, the answer is a reset */
	addr.sin6_port = net_htons(SERVER_PORT + 1);
	zassert_ok(zsock_fcntl(sock, ZVFS_F_SETFL, ZVFS_O_NONBLOCK));
	zassert_equal(zsock_connect(sock, (struct net_sockaddr *)&addr, sizeof(addr)), -1);
	zassert_equal(errno, EINPROGRESS);
}

static void do_iface_down(int sock)
{
	ARG_UNUSED(sock);

	zassert_ok(net_if_down(net_if_get_default()));
}

ZTEST(net_socket_poll, test_poll_data_before_wait)
{
	open_connection();
	poll_with_window(do_send, server, client, ZSOCK_POLLIN);
}

ZTEST(net_socket_poll, test_poll_connection_before_wait)
{
	open_listener();
	poll_with_window(do_connect, client, listener, ZSOCK_POLLIN);
}

ZTEST(net_socket_poll, test_poll_peer_close_before_wait)
{
	int sock;

	open_connection();
	sock = server;
	server = -1;
	poll_with_window(do_close, sock, client, ZSOCK_POLLIN | ZSOCK_POLLHUP);
}

ZTEST(net_socket_poll, test_poll_peer_reset_before_wait)
{
	int sock;

	open_connection();
	sock = server;
	server = -1;
	poll_with_window(do_reset, sock, client, ZSOCK_POLLIN | ZSOCK_POLLERR | ZSOCK_POLLHUP);
}

ZTEST(net_socket_poll, test_poll_shutdown_before_wait)
{
	open_connection();
	poll_with_window(do_shutdown, client, client, ZSOCK_POLLIN | ZSOCK_POLLHUP);
}

ZTEST(net_socket_poll, test_poll_close_before_wait)
{
	int sock;

	open_connection();
	sock = client;
	client = -1;
	poll_with_window(do_close, sock, sock, ZSOCK_POLLNVAL);
}

ZTEST(net_socket_poll, test_poll_refused_before_wait)
{
	open_listener();
	poll_with_window(do_connect_refused, client, client, ZSOCK_POLLERR);
}

ZTEST(net_socket_poll, test_poll_listener_error_before_wait)
{
	open_listener();
	poll_with_window(do_iface_down, -1, listener, ZSOCK_POLLERR);
}

#define POLLER_STACK_SIZE 2048
#define POLLER_SETTLE_MS  20
#define POLLER_COUNT      2

struct poller {
	struct zsock_pollfd pfd;
	int timeout;
	int res;
	uint32_t elapsed;
};

static struct poller pollers[POLLER_COUNT];
static struct k_thread poller_threads[POLLER_COUNT];
static K_THREAD_STACK_ARRAY_DEFINE(poller_stacks, POLLER_COUNT, POLLER_STACK_SIZE);

static void poller_thread(void *p1, void *p2, void *p3)
{
	struct poller *poller = p1;
	uint32_t start = k_uptime_get_32();

	ARG_UNUSED(p2);
	ARG_UNUSED(p3);

	poller->res = zsock_poll(&poller->pfd, 1, poller->timeout);
	poller->elapsed = k_uptime_get_32() - start;
}

/* The pollers have a lower priority than the test. They run only while it sleeps */
static void start_pollers(int sock, int count, int timeout)
{
	for (int i = 0; i < count; i++) {
		pollers[i] = (struct poller){
			.pfd = {.fd = sock, .events = ZSOCK_POLLIN},
			.timeout = timeout,
			.res = -1,
		};
		(void)k_thread_create(&poller_threads[i], poller_stacks[i],
				      K_THREAD_STACK_SIZEOF(poller_stacks[i]), poller_thread,
				      &pollers[i], NULL, NULL, K_PRIO_PREEMPT(1), 0, K_NO_WAIT);
	}

	/* Let them wait */
	k_msleep(POLLER_SETTLE_MS);
}

static void join_pollers(int count)
{
	for (int i = 0; i < count; i++) {
		zassert_ok(k_thread_join(&poller_threads[i], K_FOREVER));
	}
}

static void check_pollers_woke(int count)
{
	for (int i = 0; i < count; i++) {
		zassert_true(pollers[i].res >= 0, "poller %d: %d", i, pollers[i].res);
		zassert_true(pollers[i].elapsed < WINDOW_WAKE_MS, "poller %d woke after %u ms", i,
			     pollers[i].elapsed);
	}
}

/* Two threads wait, and a third one is about to: the end of the connection has to
 * reach all of them.
 */
ZTEST(net_socket_poll, test_poll_peer_close_wakes_every_poller)
{
	int sock;

	open_connection();
	sock = server;
	server = -1;

	start_pollers(client, POLLER_COUNT, WINDOW_TIMEOUT_MS);
	poll_with_window(do_close, sock, client, ZSOCK_POLLIN | ZSOCK_POLLHUP);
	join_pollers(POLLER_COUNT);

	check_pollers_woke(POLLER_COUNT);
	for (int i = 0; i < POLLER_COUNT; i++) {
		zassert_equal(pollers[i].res, 1, "poller %d: %d", i, pollers[i].res);
		zassert_equal(pollers[i].pfd.revents, ZSOCK_POLLIN | ZSOCK_POLLHUP,
			      "poller %d: 0x%x", i, pollers[i].pfd.revents);
	}
}

ZTEST(net_socket_poll, test_poll_tcp_close_wakes_every_poller)
{
	int sock;

	open_connection();
	sock = client;
	client = -1;

	start_pollers(sock, POLLER_COUNT, WINDOW_TIMEOUT_MS);
	do_close(sock);
	join_pollers(POLLER_COUNT);

	check_pollers_woke(POLLER_COUNT);
}

/* The descriptor is closed and its number is in use again before the poller runs.
 * It must not wait for the new socket then.
 */
ZTEST(net_socket_poll, test_poll_close_and_reopen)
{
	struct net_sockaddr_in6 addr;
	int sock;

	/* The poller must not run between the close and the open */
	Z_TEST_SKIP_IFDEF(CONFIG_SMP);

	prepare_sock_udp_v6(MY_IPV6_ADDR, ANY_PORT, &sock, &addr);
	start_pollers(sock, 1, WINDOW_TIMEOUT_MS);

	do_close(sock);
	prepare_sock_udp_v6(MY_IPV6_ADDR, ANY_PORT, &client, &addr);
	zassert_equal(client, sock, "the number was not used again");
	join_pollers(1);

	check_pollers_woke(1);
}

static bool idle_ran;

static void idle_thread(void *p1, void *p2, void *p3)
{
	ARG_UNUSED(p1);
	ARG_UNUSED(p2);
	ARG_UNUSED(p3);

	idle_ran = true;
}

/* Data that was read before poll() must not wake it, and poll() must sleep */
ZTEST(net_socket_poll, test_poll_waits_after_data_was_read)
{
	struct zsock_pollfd pfd;
	uint32_t elapsed;

	open_connection();
	do_send(server);
	k_msleep(WINDOW_SETTLE_MS);
	do_recv(client);

	idle_ran = false;
	(void)k_thread_create(&poller_threads[0], poller_stacks[0],
			      K_THREAD_STACK_SIZEOF(poller_stacks[0]), idle_thread, NULL, NULL,
			      NULL, K_LOWEST_APPLICATION_THREAD_PRIO, 0, K_NO_WAIT);

	pfd = (struct zsock_pollfd){.fd = client, .events = ZSOCK_POLLIN};
	elapsed = k_uptime_get_32();
	zassert_equal(zsock_poll(&pfd, 1, 100), 0);
	elapsed = k_uptime_get_32() - elapsed;
	zassert_true(elapsed >= 100U, "poll() returned after %u ms", elapsed);
	zassert_true(idle_ran, "poll() did not sleep");
	zassert_ok(k_thread_join(&poller_threads[0], K_FOREVER));

	do_send(server);
	zassert_equal(zsock_poll(&pfd, 1, WINDOW_TIMEOUT_MS), 1);
	zassert_equal(pfd.revents, ZSOCK_POLLIN);
}

/* Data wakes the poller, but another thread reads it before the poller runs. The
 * poller has to wait on, and to see what comes next.
 */
ZTEST(net_socket_poll, test_poll_waits_after_data_was_taken)
{
	int old_prio = k_thread_priority_get(k_current_get());

	/* The poller must not run before the data is read */
	Z_TEST_SKIP_IFDEF(CONFIG_SMP);

	open_connection();

	start_pollers(client, 1, WINDOW_TIMEOUT_MS);

	/* Below the network threads, and above the poller */
	k_thread_priority_set(k_current_get(), K_PRIO_PREEMPT(0));
	do_send(server);
	/* TCP sends from its work queue, which does not run without this */
	k_yield();
	do_recv(client);
	k_thread_priority_set(k_current_get(), old_prio);

	k_msleep(WINDOW_SETTLE_MS);
	zassert_equal(pollers[0].res, -1, "poll() returned %d", pollers[0].res);

	do_send(server);
	join_pollers(1);
	check_pollers_woke(1);
	zassert_equal(pollers[0].res, 1);
	zassert_equal(pollers[0].pfd.revents, ZSOCK_POLLIN);
}

static void after(void *fixture)
{
	struct net_if *iface = net_if_get_default();

	if (!net_if_is_admin_up(iface)) {
		struct net_in6_addr addr = NET_IN6ADDR_LOOPBACK_INIT;

		/* The address was removed when the interface went down */
		zassert_ok(net_if_up(iface));
		zassert_not_null(net_if_ipv6_addr_add(iface, &addr, NET_ADDR_MANUAL, 0));
	}

	close_socks(fixture);
}

ZTEST_SUITE(net_socket_poll, NULL, NULL, NULL, after, NULL);
