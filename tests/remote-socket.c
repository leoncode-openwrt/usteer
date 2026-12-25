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
static unsigned int announcements, deliveries[256], ipv6_sends;
static unsigned int fail_dest, lan = 0xc0000201;

void usteer_update_time(void)
{
	/* Tests advance the monotonic clock explicitly. */
}

void debug_msg(int level, const char *func, int line, const char *format, ...)
{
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
		ifr->ifr_mtu = 1500;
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
	if (config.hybrid_ipv4) {
		assert(pkt->ipi_ifindex == 7 && cmsg->cmsg_type == IP_PKTINFO);
		if (addr == INADDR_BROADCAST) {
			struct discovery *d = iov->iov_base;

			assert(iov->iov_len == 8 && ntohl(d->magic) == DISCOVERY_MAGIC);
			assert(ntohl(d->id) == local_id);
			announcements++;
		} else {
			struct apmsg msg;

			assert((addr >> 8) == (lan >> 8) && addr != lan);
			assert(iov->iov_len <= 1200 && parse_apmsg(&msg, iov->iov_base));
			deliveries[addr & 255]++;
			if ((addr & 255) == fail_dest) {
				errno = ENETUNREACH;
				return -1;
			}
		}
	} else {
		assert(addr == INADDR_BROADCAST);
	}
	return iov->iov_len;
}

static ssize_t mock_sendto(int fd, const void *data, size_t len, int flags,
			   const struct sockaddr *addr, socklen_t addrlen)
{
	assert(config.ipv6 && addr->sa_family == AF_INET6);
	ipv6_sends++;
	return len;
}

static void hello(struct interface *iface, uint32_t addr, uint32_t id)
{
	struct discovery d = { htonl(DISCOVERY_MAGIC), htonl(id) };
	struct apmsg msg;

	assert(!interface_parse_msg(iface, &msg, &d, sizeof(d), htonl(addr)));
}

static void test_hybrid(struct interface *iface)
{
	struct discovery bad = { htonl(DISCOVERY_MAGIC + 1), htonl(9) };
	struct apmsg msg;
	void *nodes, *node, *stations;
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
	interface_send_msg(iface, buf.head);
	assert(sends == 1);

	/* A legacy broadcast with a node is eligible. A unicast is not. */
	blob_buf_init(&buf, 0);
	blob_put_int32(&buf, APMSG_ID, 3);
	blob_put_int32(&buf, APMSG_SEQ, 2);
	nodes = blob_nest_start(&buf, APMSG_NODES);
	node = blob_nest_start(&buf, 0);
	blob_put_string(&buf, APMSG_NODE_NAME, "test");
	blob_put_string(&buf, APMSG_NODE_SSID, "test");
	blob_put(&buf, APMSG_NODE_BSSID, "123456", 6);
	blob_put_int32(&buf, APMSG_NODE_FREQ, 2412);
	blob_put_int32(&buf, APMSG_NODE_N_ASSOC, 40);
	stations = blob_nest_start(&buf, APMSG_NODE_STATIONS);
	for (i = 0; i < 40; i++)
		blob_put(&buf, 0, (char[48]){}, 48);
	blob_nest_end(&buf, stations);
	blob_nest_end(&buf, node);
	blob_nest_end(&buf, nodes);
	assert(interface_parse_msg(iface, &msg, buf.head, blob_pad_len(buf.head), 0));
	interface_send_msg(iface, buf.head);
	assert(sends == 1);
	hello(iface, lan + 1, 2);
	hello(iface, lan + 1, 2);
	assert(interface_parse_msg(iface, &msg, buf.head, blob_pad_len(buf.head), htonl(lan + 2)));
	fail_dest = 2;
	interface_send_msg(iface, buf.head);
	assert(errors == 1 && deliveries[2] == 2 && deliveries[3] == 2 && sends == 5);
	fail_dest = 0;

	current_time += PEER_LIFETIME - 1;
	hello(iface, lan + 3, 2); /* same ID, new address */
	hello(iface, lan + 3, 4); /* restarted at that address */
	current_time++;
	interface_send_msg(iface, buf.head);
	assert(sends == 7 && deliveries[4] == 2);
	current_time += PEER_LIFETIME;
	interface_send_msg(iface, buf.head);
	assert(sends == 7);
	for (i = 1; i < 50; i++)
		hello(iface, lan + i, 100 + i);
	interface_send_msg(iface, buf.head);
	assert(sends == 7 + 2 * ARRAY_SIZE(iface->peers));
	before = sends;
	lan += 256;
	interface_send_msg(iface, buf.head);
	assert(sends == before);
	config.ipv6 = true;
	interface_announce(iface);
	interface_send_msg(iface, buf.head);
	assert(sends == before && ipv6_sends == 2);
	config.ipv6 = false;
	config.local_mode = true;
	interface_announce(iface);
	interface_send_msg(iface, buf.head);
	assert(sends == before && errors == 1);
}

static void test_partial_update(void)
{
	struct interface iface = { .ifindex = 7 };
	void *nodes, *node;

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

	blob_buf_init(&buf, 0);
	blob_put_int32(&buf, APMSG_ID, local_id);
	blob_put_int32(&buf, APMSG_SEQ, 3);
	nodes = blob_nest_start(&buf, APMSG_NODES);
	node = blob_nest_start(&buf, 0);
	blob_put(&buf, APMSG_NODE_NODE_INFO, (char[1400]){}, 1400);
	blob_put(&buf, APMSG_NODE_STATIONS, NULL, 0);
	blob_nest_end(&buf, node);
	node = blob_nest_start(&buf, 0);
	blob_put_string(&buf, APMSG_NODE_NAME, "test");
	blob_put_string(&buf, APMSG_NODE_SSID, "test");
	blob_put(&buf, APMSG_NODE_BSSID, "123456", 6);
	blob_put_int32(&buf, APMSG_NODE_FREQ, 2412);
	blob_put_int32(&buf, APMSG_NODE_N_ASSOC, 0);
	blob_put(&buf, APMSG_NODE_STATIONS, NULL, 0);
	blob_nest_end(&buf, node);
	blob_nest_end(&buf, nodes);

	/* Report both the skipped node and a unicast failure, and keep sending. */
	sends = errors = 0;
	fail_dest = 2;
	deliveries[2] = deliveries[3] = 0;
	interface_send_msg(&iface, buf.head);
	assert(errors == 2 && sends == 2 && deliveries[2] == 1 && deliveries[3] == 1);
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
	interface_send_msg(&iface, buf.head);
	assert(!mtu_queries && !sends && !errors);
	/* Descriptor zero remains usable after a receive error removes the watch. */
	remote_fd.fd = 0;
	remote_fd.registered = true;
	interface_send_msg(&iface, buf.head);
	assert(mtu_queries == 1 && sends == 1 && !errors);
	remote_fd.registered = false;
	interface_send_msg(&iface, buf.head);
	assert(mtu_queries == 2 && sends == 2 && !errors);
	fail_mtu = true;
	interface_send_msg(&iface, buf.head);
	assert(mtu_queries == 3 && sends == 2 && errors == 1);
	remote_fd.fd = -1;
	interface_send_msg(&iface, buf.head);
	assert(mtu_queries == 3 && sends == 2 && errors == 1);
	test_hybrid(&iface);
	test_partial_update();
	blob_buf_free(&buf);
	puts("remote-socket: all tests passed");
	return 0;
}
