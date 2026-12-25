/* SPDX-License-Identifier: GPL-2.0-only */
#define _GNU_SOURCE
#include <assert.h>
#include <stdarg.h>
#include <sys/ioctl.h>
#include <sys/socket.h>

static int mock_ioctl(int fd, unsigned long request, ...);
static ssize_t mock_sendmsg(int fd, const struct msghdr *msg, int flags);
static ssize_t mock_sendto(int fd, const void *data, size_t len, int flags,
			   const struct sockaddr *addr, socklen_t addrlen);
#define ioctl mock_ioctl
#define sendmsg mock_sendmsg
#define sendto mock_sendto
#include "../remote.c"
#undef ioctl
#undef sendmsg
#undef sendto

struct usteer_config config;
uint64_t current_time;
static unsigned int mtu_queries, sends, errors;
static bool fail_mtu;
static int send_error;
static unsigned char expected_frame[USTEER_REMOTE_MAX_PAYLOAD];
static size_t expected_size;
static unsigned int mtu = 1500;
static unsigned int announcements, deliveries[256], ipv6_sends;
static unsigned int fail_dest, lan = 0xc0000201;

void usteer_update_time(void)
{
	/* Tests advance the monotonic clock explicitly. */
}

void debug_msg(int level, const char *func, int line, const char *format, ...)
{
	assert(level == MSG_FATAL);
	errors++;
}

static int mock_ioctl(int fd, unsigned long request, ...)
{
	struct ifreq *ifr;
	va_list ap;

	assert(fd == 0);
	va_start(ap, request);
	ifr = va_arg(ap, struct ifreq *);
	va_end(ap);
	switch (request) {
	case SIOCGIFMTU:
		mtu_queries++;
		if (fail_mtu) {
			errno = ENODEV;
			return -1;
		}
		ifr->ifr_mtu = mtu;
		break;
	case SIOCGIFINDEX:
		ifr->ifr_ifindex = 7;
		break;
	case SIOCGIFADDR:
		((struct sockaddr_in *)&ifr->ifr_addr)->sin_addr.s_addr = htonl(lan);
		break;
	case SIOCGIFNETMASK:
		((struct sockaddr_in *)&ifr->ifr_netmask)->sin_addr.s_addr = htonl(0xffffff00);
		break;
	default:
		assert(0);
	}
	return 0;
}

static void check_payload(const void *payload, size_t len)
{
	struct apmsg msg;

	assert(len <= usteer_message_payload_limit(mtu, config.ipv6));
	if (expected_size) {
		assert(len == expected_size);
		assert(!memcmp(payload, expected_frame, len));
	} else {
		assert(len >= sizeof(struct blob_attr));
		assert(blob_pad_len((struct blob_attr *)payload) == len);
		assert(parse_apmsg(&msg, (struct blob_attr *)payload));
	}
}

static ssize_t mock_sendmsg(int fd, const struct msghdr *msg, int flags)
{
	struct sockaddr_in *dest = msg->msg_name;
	struct iovec *iov = msg->msg_iov;
	struct cmsghdr *cmsg = CMSG_FIRSTHDR(msg);
	struct in_pktinfo *pkt = (struct in_pktinfo *)CMSG_DATA(cmsg);
	unsigned int addr = ntohl(dest->sin_addr.s_addr);

	assert(fd == 0 && msg->msg_iovlen == 1);
	assert(dest->sin_port == htons(APMGR_PORT) && dest->sin_family == AF_INET);
	sends++;
	if (send_error) {
		errno = send_error;
		return -1;
	}
	if (config.hybrid_ipv4) {
		assert(pkt->ipi_ifindex == 7 && cmsg->cmsg_type == IP_PKTINFO);
		if (addr == INADDR_BROADCAST) {
			struct discovery *d = iov->iov_base;

			assert(iov->iov_len == 8 && ntohl(d->magic) == DISCOVERY_MAGIC);
			assert(ntohl(d->id) == local_id);
			announcements++;
		} else {
			assert((addr >> 8) == (lan >> 8) && addr != lan);
			check_payload(iov->iov_base, iov->iov_len);
			deliveries[addr & 255]++;
			if ((addr & 255) == fail_dest) {
				errno = ENETUNREACH;
				return -1;
			}
		}
	} else {
		assert(addr == INADDR_BROADCAST);
		check_payload(iov->iov_base, iov->iov_len);
	}
	return iov->iov_len;
}

static ssize_t mock_sendto(int fd, const void *data, size_t len, int flags,
			   const struct sockaddr *addr, socklen_t addrlen)
{
	assert(config.ipv6 && addr->sa_family == AF_INET6);
	check_payload(data, len);
	ipv6_sends++;
	return len;
}

static void hello(struct interface *iface, uint32_t addr, uint32_t id)
{
	struct discovery d = { htonl(DISCOVERY_MAGIC), htonl(id) };
	struct apmsg msg;

	assert(!interface_parse_msg(iface, &msg, &d, sizeof(d), htonl(addr)));
}

static void make_update(void)
{
	void *nodes, *node, *stations;
	unsigned int i;

	blob_buf_init(&buf, 0);
	blob_put_int32(&buf, APMSG_ID, 3);
	blob_put_int32(&buf, APMSG_SEQ, 2);
	nodes = blob_nest_start(&buf, APMSG_NODES);
	node = blob_nest_start(&buf, 0);
	blob_put_string(&buf, APMSG_NODE_NAME, "test");
	blob_put_string(&buf, APMSG_NODE_SSID, "test");
	blob_put(&buf, APMSG_NODE_BSSID, "123456", 6);
	blob_put_int32(&buf, APMSG_NODE_FREQ, 2412);
	blob_put_int32(&buf, APMSG_NODE_N_ASSOC, 36);
	stations = blob_nest_start(&buf, APMSG_NODE_STATIONS);
	for (i = 0; i < 36; i++) {
		uint8_t addr[6] = { 2, 0, 0, 0, 0, i };
		void *station = blob_nest_start(&buf, 0);

		blob_put(&buf, APMSG_STA_ADDR, addr, sizeof(addr));
		blob_put_int32(&buf, APMSG_STA_SIGNAL, -40 - i);
		blob_put_int32(&buf, APMSG_STA_TIMEOUT, 1000);
		blob_put_int32(&buf, APMSG_STA_SEEN, i * 17);
		blob_put_int32(&buf, APMSG_STA_LAST_CONNECTED, i * 23);
		blob_put_int8(&buf, APMSG_STA_CONNECTED, 0);
		blob_nest_end(&buf, station);
	}
	blob_nest_end(&buf, stations);
	blob_nest_end(&buf, node);
	blob_nest_end(&buf, nodes);
}

static void test_hybrid(struct interface *iface)
{
	struct discovery bad = { htonl(DISCOVERY_MAGIC + 1), htonl(9) };
	struct apmsg msg;
	unsigned int i, before;

	local_id = 1;
	current_time = 100;
	iface->ifindex = 7;
	remote_fd.fd = 0;
	/* A receive error has removed the watch but left the socket open. */
	remote_fd.registered = false;
	fail_mtu = false;
	sends = errors = 0;
	hello(iface, lan + 1, 2);
	config.hybrid_ipv4 = true;
	interface_announce(iface);
	assert(announcements == 1);
	hello(iface, lan, 2);
	hello(iface, lan + 1, local_id);
	hello(iface, lan - 1, 3);
	hello(iface, lan + 254, 4);
	hello(iface, lan + 256, 5);
	hello(iface, 0, 6);
	assert(!interface_parse_msg(iface, &msg, &bad, sizeof(bad), htonl(lan + 1)));
	assert(!interface_parse_msg(iface, &msg, &bad, 2, htonl(lan + 1)));
	make_update();
	interface_send_msg(iface, buf.head, true);
	assert(sends == 1);

	/* A legacy broadcast with a node is eligible. A unicast is not. */
	assert(interface_parse_msg(iface, &msg, buf.head, blob_pad_len(buf.head), 0));
	interface_send_msg(iface, buf.head, true);
	assert(sends == 1);
	hello(iface, lan + 1, 2);
	hello(iface, lan + 1, 2);
	assert(interface_parse_msg(iface, &msg, buf.head, blob_pad_len(buf.head), htonl(lan + 2)));
	fail_dest = 2;
	interface_send_msg(iface, buf.head, true);
	assert(errors == 1 && deliveries[2] == 2 && deliveries[3] == 2 && sends == 5);
	fail_dest = 0;

	current_time += PEER_LIFETIME - 1;
	hello(iface, lan + 3, 2); /* same ID, new address */
	hello(iface, lan + 3, 4); /* restarted at that address */
	current_time++;
	interface_send_msg(iface, buf.head, true);
	assert(sends == 7 && deliveries[4] == 2);
	current_time += PEER_LIFETIME;
	interface_send_msg(iface, buf.head, true);
	assert(sends == 7);
	for (i = 1; i < 50; i++)
		hello(iface, lan + i, 100 + i);
	interface_send_msg(iface, buf.head, true);
	assert(sends == 7 + 2 * ARRAY_SIZE(iface->peers));
	before = sends;
	lan += 256;
	interface_send_msg(iface, buf.head, true);
	assert(sends == before);
	config.ipv6 = true;
	interface_announce(iface);
	interface_send_msg(iface, buf.head, true);
	assert(sends == before && ipv6_sends == 2);
	config.ipv6 = false;
	config.local_mode = true;
	interface_announce(iface);
	interface_send_msg(iface, buf.head, true);
	assert(sends == before && errors == 1);
}

static void make_node_update(unsigned int oversized, bool include_small)
{
	void *nodes, *node;
	unsigned int i;

	blob_buf_init(&buf, 0);
	blob_put_int32(&buf, APMSG_ID, 1);
	blob_put_int32(&buf, APMSG_SEQ, 3);
	nodes = blob_nest_start(&buf, APMSG_NODES);
	for (i = 0; i < oversized; i++) {
		node = blob_nest_start(&buf, 0);
		blob_put(&buf, APMSG_NODE_NODE_INFO, (char[1400]){}, 1400);
		blob_put(&buf, APMSG_NODE_STATIONS, NULL, 0);
		blob_nest_end(&buf, node);
	}
	if (!include_small) {
		blob_nest_end(&buf, nodes);
		return;
	}
	node = blob_nest_start(&buf, 0);
	blob_put_string(&buf, APMSG_NODE_NAME, "test");
	blob_put_string(&buf, APMSG_NODE_SSID, "test");
	blob_put(&buf, APMSG_NODE_BSSID, "123456", 6);
	blob_put_int32(&buf, APMSG_NODE_FREQ, 2412);
	blob_put_int32(&buf, APMSG_NODE_N_ASSOC, 0);
	blob_put(&buf, APMSG_NODE_STATIONS, NULL, 0);
	blob_nest_end(&buf, node);
	blob_nest_end(&buf, nodes);
}

static void make_partial_update(unsigned int oversized)
{
	make_node_update(oversized, true);
}

static void test_size_warnings(void)
{
	struct interface a = {}, b = {};

	a.node.avl.key = "test0";
	b.node.avl.key = "test1";
	remote_fd.fd = 0;
	fail_mtu = false;
	sends = errors = 0;

	/* Nothing fits. Repeated full and station updates share a warning. */
	make_node_update(1, false);
	interface_send_msg(&a, buf.head, true);
	interface_send_msg(&a, buf.head, true);
	interface_send_msg(&a, buf.head, false);
	assert(errors == 1 && !sends);
	interface_send_msg(&b, buf.head, false);
	interface_send_msg(&b, buf.head, false);
	assert(errors == 2 && !sends);

	/* Successful station updates and socket errors do not clear it. */
	make_partial_update(0);
	interface_send_msg(&a, buf.head, false);
	send_error = EMSGSIZE;
	interface_send_msg(&a, buf.head, true);
	interface_send_msg(&a, buf.head, true);
	send_error = 0;
	assert(errors == 4 && sends == 3);
	make_node_update(1, false);
	interface_send_msg(&a, buf.head, true);
	assert(errors == 4);

	/* A station may belong to a node already reported as skipped. */
	make_partial_update(1);
	interface_send_msg(&a, buf.head, true);
	assert(errors == 5);
	make_node_update(1, false);
	interface_send_msg(&a, buf.head, false);
	assert(errors == 5);
	interface_send_msg(&a, buf.head, true);
	assert(errors == 6);

	/* Only a clean full update establishes recovery on this interface. */
	make_partial_update(0);
	interface_send_msg(&a, buf.head, true);
	make_node_update(1, false);
	interface_send_msg(&a, buf.head, false);
	assert(errors == 7 && sends == 5);
	interface_send_msg(&b, buf.head, true);
	assert(errors == 7 && sends == 5);
}

static void test_skip_warnings(void)
{
	struct interface a = {}, b = {};

	a.node.avl.key = "test0";
	b.node.avl.key = "test1";
	remote_fd.fd = 0;
	fail_mtu = false;
	sends = errors = 0;
	make_partial_update(1);
	interface_send_msg(&a, buf.head, true);
	assert(errors == 1);
	interface_send_msg(&a, buf.head, true);
	assert(errors == 1 && sends == 2);
	interface_send_msg(&b, buf.head, true);
	assert(errors == 2);

	/* A station update or a failed MTU query cannot establish recovery. */
	make_partial_update(0);
	interface_send_msg(&a, buf.head, false);
	fail_mtu = true;
	interface_send_msg(&a, buf.head, true);
	fail_mtu = false;
	assert(errors == 3);
	make_partial_update(1);
	interface_send_msg(&a, buf.head, true);
	assert(errors == 3);

	make_partial_update(2);
	interface_send_msg(&a, buf.head, true);
	interface_send_msg(&a, buf.head, true);
	assert(errors == 4);
	make_partial_update(0);
	interface_send_msg(&a, buf.head, true);
	assert(errors == 4);
	make_partial_update(2);
	interface_send_msg(&a, buf.head, true);
	assert(errors == 5 && sends == 9);
	make_partial_update(1);
	interface_send_msg(&a, buf.head, true);
	interface_send_msg(&b, buf.head, true);
	assert(errors == 6 && sends == 11);

	/* Send failures remain visible and do not clear a previous warning. */
	make_partial_update(0);
	send_error = ENETUNREACH;
	interface_send_msg(&a, buf.head, true);
	interface_send_msg(&a, buf.head, true);
	send_error = 0;
	assert(errors == 8);
	make_partial_update(1);
	interface_send_msg(&a, buf.head, true);
	assert(errors == 8 && sends == 14);
}

static void test_partial_update(void)
{
	struct interface iface = { .ifindex = 7 };

	iface.node.avl.key = "test0";
	remote_fd.fd = 0;
	local_id = 1;
	lan = 0xc0000201;
	fail_mtu = false;
	config.ipv6 = false;
	config.local_mode = false;
	config.hybrid_ipv4 = true;
	hello(&iface, lan + 1, 101);
	hello(&iface, lan + 2, 102);

	make_partial_update(1);

	/* Report both the skipped node and a unicast failure, and keep sending. */
	sends = errors = 0;
	fail_dest = 2;
	deliveries[2] = deliveries[3] = 0;
	interface_send_msg(&iface, buf.head, true);
	assert(errors == 2 && sends == 2 && deliveries[2] == 1 && deliveries[3] == 1);
	/* Repeated skips are quiet, but each failed delivery is still logged. */
	interface_send_msg(&iface, buf.head, true);
	assert(errors == 3 && sends == 4 && deliveries[3] == 2);
	make_partial_update(0);
	interface_send_msg(&iface, buf.head, true);
	assert(errors == 4);
	fail_dest = 0;
	make_partial_update(1);
	interface_send_msg(&iface, buf.head, true);
	assert(errors == 4 && sends == 8);
}

static void test_zstd_limit(void)
{
	static unsigned char raw[APMGR_BUFLEN + 1];
	unsigned char frame[USTEER_REMOTE_MAX_PAYLOAD];
	void *data = frame;
	size_t len;

	len = usteer_zstd_encode(raw, APMGR_BUFLEN, frame, sizeof(frame));
	assert(len);
	assert(usteer_zstd_decode(&data, len) == APMGR_BUFLEN);
	assert(!memcmp(data, raw, APMGR_BUFLEN));
	assert(!usteer_zstd_encode(raw, sizeof(raw), frame, sizeof(frame)));
}

static void test_zstd(void)
{
	struct interface iface = { .ifindex = 7 };
	struct apmsg msg;
	unsigned char scratch[USTEER_REMOTE_MAX_PAYLOAD + 1] = {};
	size_t raw;
	void *decoded;
	unsigned int i;

	iface.node.avl.key = "test0";
	config = (struct usteer_config){ .hybrid_ipv4 = true, .remote_zstd = true };
	remote_fd.fd = 0;
	local_id = 1;
	fail_dest = 0;
	sends = announcements = errors = ipv6_sends = 0;
	make_update();
	raw = blob_pad_len(buf.head);
	assert(raw > USTEER_REMOTE_MAX_PAYLOAD);
	for (i = 1; i <= 8; i++)
		hello(&iface, lan + i, 100 + i);

	interface_announce(&iface);
	assert(announcements == 1 && sends == 1);
	expected_size = usteer_zstd_encode(buf.head, raw, expected_frame, sizeof(expected_frame));
	if (!usteer_zstd_available()) {
		assert(!expected_size);
		interface_send_msg(&iface, buf.head, true);
		assert(sends == 17 && !errors);
		puts("remote-socket: libzstd unavailable, verified plain fallback");
		return;
	}

	assert(expected_size && expected_size < sizeof(expected_frame));
	iface.size_warning = 1;
	fail_dest = 2;
	interface_send_msg(&iface, buf.head, true);
	assert(sends == 9 && errors == 1 && iface.size_warning == 1);
	fail_dest = 0;
	config.hybrid_ipv4 = false;
	interface_send_msg(&iface, buf.head, true);
	assert(sends == 10 && !iface.size_warning);
	config.ipv6 = true;
	interface_send_msg(&iface, buf.head, true);
	assert(ipv6_sends == 1);

	/* An upgraded receiver can decode before its own sender is enabled. */
	config.remote_zstd = false;
	decoded = expected_frame;
	assert(usteer_zstd_decode(&decoded, expected_size) == (int)raw);
	assert(!memcmp(decoded, buf.head, raw));
	assert(interface_parse_msg(&iface, &msg, expected_frame, expected_size, 0));
	assert(msg.id == 3 && msg.seq == 2);
	assert(!interface_parse_msg(&iface, &msg, expected_frame, expected_size - 1, 0));
	assert(!interface_parse_msg(&iface, &msg, expected_frame, expected_size + 1, 0));
	assert(!usteer_zstd_encode(buf.head, raw, scratch, expected_size - 1));
	memcpy(scratch, expected_frame, expected_size);
	assert(!interface_parse_msg(&iface, &msg, scratch, sizeof(scratch), 0));
	test_zstd_limit();
	assert(!usteer_zstd_encode("tiny", 4, scratch, sizeof(expected_frame)));

	/* If a whole frame cannot fit, use independently parseable batches. */
	config.ipv6 = false;
	config.remote_zstd = true;
	sends = 0;
	mtu = 228;
	assert(expected_size > usteer_message_payload_limit(mtu, false));
	expected_size = 0;
	interface_send_msg(&iface, buf.head, true);
	assert(sends > 1 && errors == 1);
	mtu = 1500;
	puts("remote-socket: zstd round trip and fan-out passed");
}

static void test_host_order(void)
{
	static const uintptr_t ids[] = {
		0, 1, 0x7fffffff, 0x80000000, 0x80000001, 0xffffffff,
	};
	unsigned int i, j;

	for (i = 0; i < ARRAY_SIZE(ids); i++)
		for (j = 0; j < ARRAY_SIZE(ids); j++) {
			int cmp = remote_host_cmp((void *)ids[i], (void *)ids[j], NULL);

			assert((cmp > 0) == (i < j));
			assert((cmp < 0) == (i > j));
		}
}

int main(void)
{
	struct interface iface = {};

	test_host_order();
	iface.node.avl.key = "test0";
	blob_buf_init(&buf, 0);
	blob_put_int32(&buf, APMSG_ID, 1);
	blob_put_int32(&buf, APMSG_SEQ, 1);
	blob_put(&buf, APMSG_NODES, NULL, 0);
	assert(remote_fd.fd == -1 && !remote_fd.registered);
	interface_send_msg(&iface, buf.head, true);
	assert(!mtu_queries && !sends && !errors);
	/* Descriptor zero remains usable after a receive error removes the watch. */
	remote_fd.fd = 0;
	remote_fd.registered = true;
	interface_send_msg(&iface, buf.head, true);
	assert(mtu_queries == 1 && sends == 1 && !errors);
	remote_fd.registered = false;
	interface_send_msg(&iface, buf.head, true);
	assert(mtu_queries == 2 && sends == 2 && !errors);
	fail_mtu = true;
	interface_send_msg(&iface, buf.head, true);
	assert(mtu_queries == 3 && sends == 2 && errors == 1);
	remote_fd.fd = -1;
	interface_send_msg(&iface, buf.head, true);
	assert(mtu_queries == 3 && sends == 2 && errors == 1);
	test_size_warnings();
	test_skip_warnings();
	test_hybrid(&iface);
	test_partial_update();
	test_zstd();
	blob_buf_free(&buf);
	puts("remote-socket: all tests passed");
	return 0;
}
