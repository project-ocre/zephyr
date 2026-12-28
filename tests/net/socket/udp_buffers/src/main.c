/*
 * SPDX-FileCopyrightText: Copyright The Zephyr Project Contributors
 * SPDX-License-Identifier: Apache-2.0
 */

/* The packets and buffers that UDP sockets share with the rest of the network */

#include <errno.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/net/net_ip.h>
#include <zephyr/net/net_pkt.h>
#include <zephyr/net/socket.h>
#include <zephyr/sys/byteorder.h>
#include <zephyr/ztest.h>

#define UDP_PORT    4242
#define MARKER_PORT 4243
#define TCP_PORT    4244 /* The first one */

/* More datagrams than there are packets and buffers */
#define COUNT (2 * MAX(CONFIG_NET_PKT_RX_COUNT, CONFIG_NET_BUF_RX_COUNT))

#define LONG_LEN     1000
#define RCVBUF_LEN   20
#define UDP_HDRS_LEN (NET_IPV4H_LEN + NET_UDPH_LEN)

static int rx = -1, tx = -1, marker = -1, listener = -1, client = -1, server = -1;
static uint8_t buf[LONG_LEN];

/* Each test has its own port, because the connection of the one before can still be closing */
static uint16_t tcp_port = TCP_PORT;

static void loopback_addr(struct net_sockaddr_in *addr, uint16_t port)
{
	memset(addr, 0, sizeof(*addr));
	addr->sin_family = NET_AF_INET;
	addr->sin_port = net_htons(port);
	addr->sin_addr.s_addr = net_htonl(0x7f000001);
}

static int send_datagram(uint16_t port, uint16_t seq, size_t len)
{
	struct net_sockaddr_in addr;

	loopback_addr(&addr, port);
	memset(buf, 0, sizeof(buf));
	sys_put_be16(seq, buf);

	return zsock_sendto(tx, buf, len, ZSOCK_MSG_DONTWAIT, (struct net_sockaddr *)&addr,
			    sizeof(addr));
}

static int recv_datagram(size_t len)
{
	ssize_t ret = zsock_recv(rx, buf, sizeof(buf), ZSOCK_MSG_DONTWAIT);

	if (ret < 0) {
		zassert_equal(errno, EAGAIN, "recv: %d", errno);
		return -1;
	}

	zassert_equal(ret, len, "%d bytes", (int)ret);

	return sys_get_be16(buf);
}

/* Wait until the network has handled all that was sent before: a datagram for another socket goes
 * through the same queues after it. It is lost if there are no buffers.
 */
static bool settle(void)
{
	uint8_t c[2];

	(void)send_datagram(MARKER_PORT, 0, sizeof(c));

	return zsock_recv(marker, c, sizeof(c), 0) == sizeof(c);
}

/* A new TCP connection carries data. Returns the step that failed, or NULL. */
static const char *check_tcp(void)
{
	struct zsock_timeval tv = {.tv_sec = 3};
	struct net_sockaddr_in addr;
	size_t got = 0;

	(void)zsock_setsockopt(listener, ZSOCK_SOL_SOCKET, ZSOCK_SO_RCVTIMEO, &tv, sizeof(tv));
	(void)zsock_setsockopt(client, ZSOCK_SOL_SOCKET, ZSOCK_SO_SNDTIMEO, &tv, sizeof(tv));
	loopback_addr(&addr, tcp_port);
	if (zsock_connect(client, (struct net_sockaddr *)&addr, sizeof(addr)) < 0) {
		return "connect";
	}

	server = zsock_accept(listener, NULL, NULL);
	if (server < 0) {
		return "accept";
	}

	(void)zsock_setsockopt(server, ZSOCK_SOL_SOCKET, ZSOCK_SO_RCVTIMEO, &tv, sizeof(tv));
	memset(buf, 'a', sizeof(buf));
	if (zsock_send(client, buf, sizeof(buf), 0) != sizeof(buf)) {
		return "send";
	}

	while (got < sizeof(buf)) {
		ssize_t ret = zsock_recv(server, buf, sizeof(buf), 0);

		if (ret <= 0) {
			return "recv";
		}
		got += ret;
	}

	return NULL;
}

/* Nobody reads rx. Returns how many datagrams it kept. */
static int run_unread(size_t len)
{
	const char *step;
	int lost = 0;
	int kept = 0;
	int seq;

	for (int i = 0; i < COUNT; i++) {
		(void)send_datagram(UDP_PORT, i, len);
		if (!settle()) {
			lost++;
		}
	}

	step = check_tcp();
	if (step != NULL) {
		TC_PRINT("TCP failed in %s, error %d\n", step, errno);
	}

	/* The first datagrams were kept, in their order */
	while ((seq = recv_datagram(len)) >= 0) {
		zassert_equal(seq, kept, "datagram %d instead of %d", seq, kept);
		kept++;
	}

	TC_PRINT("%d of %d datagrams of %zu bytes were kept, %d for another socket were lost\n",
		 kept, COUNT, len, lost);
	zassert_is_null(step, "TCP failed in %s", step);
	zassert_equal(lost, 0, "another UDP socket lost %d", lost);
	zassert_true(kept > 0 && kept < COUNT, "%d kept", kept);

	/* And new ones arrive again */
	zassert_equal(send_datagram(UDP_PORT, COUNT, len), len, "send: %d", errno);
	zassert_true(settle());
	zassert_equal(recv_datagram(len), COUNT);

	return kept;
}

/* A socket that nobody reads leaves packets and buffers for others */
ZTEST(socket_udp_buffers, test_unread_short)
{
	Z_TEST_SKIP_IFNDEF(CONFIG_NET_SOCKETS_DGRAM_RX_SHARE);
	run_unread(sizeof(uint16_t));
}

ZTEST(socket_udp_buffers, test_unread_long)
{
	Z_TEST_SKIP_IFNDEF(CONFIG_NET_SOCKETS_DGRAM_RX_SHARE);
	run_unread(LONG_LEN);
}

/* SO_RCVBUF limits what a socket keeps */
ZTEST(socket_udp_buffers, test_rcvbuf)
{
	int size = 5 * (RCVBUF_LEN + UDP_HDRS_LEN);

	zassert_ok(zsock_setsockopt(rx, ZSOCK_SOL_SOCKET, ZSOCK_SO_RCVBUF, &size, sizeof(size)));
	zassert_equal(run_unread(RCVBUF_LEN), 5);
}

/* One datagram is kept, also if it is larger than SO_RCVBUF */
ZTEST(socket_udp_buffers, test_rcvbuf_small)
{
	int size = 1;

	zassert_ok(zsock_setsockopt(rx, ZSOCK_SOL_SOCKET, ZSOCK_SO_RCVBUF, &size, sizeof(size)));
	zassert_equal(run_unread(RCVBUF_LEN), 1);
}

/* A send that must not wait does not wait for a packet either */
ZTEST(socket_udp_buffers, test_send_nowait)
{
	struct net_pkt *pkts[CONFIG_NET_PKT_TX_COUNT];
	int64_t start;
	int64_t ms;
	int err;
	int ret;

	ARRAY_FOR_EACH(pkts, i) {
		pkts[i] = net_pkt_alloc(K_NO_WAIT);
	}

	start = k_uptime_get();
	ret = send_datagram(UDP_PORT, 0, sizeof(uint16_t));
	err = errno;
	ms = k_uptime_get() - start;

	ARRAY_FOR_EACH(pkts, i) {
		if (pkts[i] != NULL) {
			net_pkt_unref(pkts[i]);
		}
	}

	TC_PRINT("sendto() returned %d, error %d, after %lld ms\n", ret, err, ms);
	zassert_equal(ret, -1);
	zassert_true(err == ENOBUFS || err == ENOMEM || err == EAGAIN, "error %d", err);
	zassert_true(ms < 100, "%lld ms", ms);
}

static void before(void *fixture)
{
	struct zsock_timeval tv = {.tv_sec = 1};
	struct net_sockaddr_in addr;

	ARG_UNUSED(fixture);

	rx = zsock_socket(NET_AF_INET, NET_SOCK_DGRAM, NET_IPPROTO_UDP);
	tx = zsock_socket(NET_AF_INET, NET_SOCK_DGRAM, NET_IPPROTO_UDP);
	marker = zsock_socket(NET_AF_INET, NET_SOCK_DGRAM, NET_IPPROTO_UDP);
	listener = zsock_socket(NET_AF_INET, NET_SOCK_STREAM, NET_IPPROTO_TCP);
	client = zsock_socket(NET_AF_INET, NET_SOCK_STREAM, NET_IPPROTO_TCP);
	zassert_true(rx >= 0 && tx >= 0 && marker >= 0 && listener >= 0 && client >= 0,
		     "socket: %d", errno);

	loopback_addr(&addr, UDP_PORT);
	zassert_ok(zsock_bind(rx, (struct net_sockaddr *)&addr, sizeof(addr)));
	loopback_addr(&addr, MARKER_PORT);
	zassert_ok(zsock_bind(marker, (struct net_sockaddr *)&addr, sizeof(addr)));
	zassert_ok(zsock_setsockopt(marker, ZSOCK_SOL_SOCKET, ZSOCK_SO_RCVTIMEO, &tv, sizeof(tv)));
	loopback_addr(&addr, tcp_port);
	zassert_ok(zsock_bind(listener, (struct net_sockaddr *)&addr, sizeof(addr)));
	zassert_ok(zsock_listen(listener, 1));
}

static void after(void *fixture)
{
	int *fds[] = {&rx, &tx, &marker, &client, &server, &listener};

	ARG_UNUSED(fixture);

	tcp_port++;

	ARRAY_FOR_EACH(fds, i) {
		if (*fds[i] >= 0) {
			(void)zsock_close(*fds[i]);
			*fds[i] = -1;
		}
	}
}

ZTEST_SUITE(socket_udp_buffers, NULL, NULL, before, after, NULL);
