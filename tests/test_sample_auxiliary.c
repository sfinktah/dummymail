#define main sample_program_main
#include "../sample.c"
#undef main

#include <assert.h>
#include <fcntl.h>

struct bridge {
	int left;
	int right;
	int result;
};

static void *bridge_peers(void *argument)
{
	struct bridge *bridge = argument;

	bridge->result = link_sockets(bridge->left, bridge->right);
	return NULL;
}

static void test_socket_bridge(void)
{
	const char first[] = "hello";
	const char second[] = "goodbye";
	char received[16];
	int left[2], right[2];
	struct bridge bridge;
	pth_t fiber;

	assert(socketpair(AF_UNIX, SOCK_STREAM, 0, left) == 0);
	assert(socketpair(AF_UNIX, SOCK_STREAM, 0, right) == 0);
	bridge.left = left[1];
	bridge.right = right[0];

	fiber = pth_spawn(PTH_ATTR_DEFAULT, bridge_peers, &bridge);
	assert(fiber);
	assert(socket_send_all(left[0], first, sizeof(first)) == 0);
	assert(pth_read(right[1], received, sizeof(first)) == sizeof(first));
	assert(memcmp(first, received, sizeof(first)) == 0);
	assert(socket_send_all(right[1], second, sizeof(second)) == 0);
	assert(pth_read(left[0], received, sizeof(second)) == sizeof(second));
	assert(memcmp(second, received, sizeof(second)) == 0);

	assert(close(left[0]) == 0);
	assert(pth_join(fiber, NULL));
	assert(bridge.result == -1);
	assert(fcntl(left[1], F_GETFD) == -1 && errno == EBADF);
	assert(fcntl(right[0], F_GETFD) == -1 && errno == EBADF);
	assert(close(right[1]) == 0);

	assert(link_sockets(-1, -1) == -1 && errno == EINVAL);
}

static void test_offender_ring(void)
{
	assert((offenders = calloc(MAX_OFFENDERS, sizeof(*offenders))));
	for (unsigned long i = 0; i < MAX_OFFENDERS; i++)
		add_offender(i + 1, "first");

	assert(lastoff == 0);
	assert(offenders[0].ip == 1 && offenders[0].count == 1);
	add_offender(2, "updated");
	assert(offenders[1].count == 2);
	assert(strcmp(offenders[1].spam, "updated") == 0);
	add_offender(MAX_OFFENDERS + 1, NULL);
	assert(lastoff == 1);
	assert(offenders[0].ip == MAX_OFFENDERS + 1 && offenders[0].count == 1);
	assert(offenders[0].spam == NULL);
	assert(offenders[1].ip == 2 && offenders[1].count == 2);

	for (size_t i = 0; i < MAX_OFFENDERS; i++)
		free(offenders[i].spam);
	free(offenders);
}

static void test_proxy_capacity(void)
{
	assert((proxies = calloc(MAX_PROXIES, sizeof(*proxies))));
	assert(get_proxy() == NULL);
	add_proxy("not-an-address");
	assert(no_proxies == 0);

	for (size_t i = 0; i <= MAX_PROXIES; i++)
		add_proxy("192.0.2.1");

	assert(no_proxies == MAX_PROXIES);
	for (size_t i = 0; i < MAX_PROXIES; i++)
		assert(strcmp(get_proxy(), "192.0.2.1") == 0);
	assert(last_proxy_used == 0);
	free(proxies);
}

int main(void)
{
	assert(pth_init());
	test_offender_ring();
	test_proxy_capacity();
	test_socket_bridge();
	assert(pth_kill());
	return 0;
}
