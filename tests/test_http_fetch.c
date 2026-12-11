#define connect_socket fixture_connect
#include "../geturl.c"
#undef connect_socket

#include <assert.h>
#include <fcntl.h>

struct fixture {
	int client;
	int server;
	const char *host;
	const char *request;
	char response[8201];
};

static struct fixture *active;

int fixture_connect(const char *host, int port, const char *source)
{
	assert(active && strcmp(host, active->host) == 0);
	assert(port == 80 && source == NULL);
	return active->client;
}

static void *respond(void *argument)
{
	struct fixture *fixture = argument;
	size_t needed = strlen(fixture->request);
	size_t used = 0;
	char request[128];

	assert(needed <= sizeof(request));
	while (used < needed) {
		ssize_t count = pth_read(fixture->server, request + used, needed - used);

		assert(count > 0);
		used += count;
	}

	assert(memcmp(request, fixture->request, needed) == 0);
	assert(socket_send_all(fixture->server, fixture->response, sizeof(fixture->response) - 1) == 0);
	assert(close(fixture->server) == 0);
	return NULL;
}

static void check_fetch(const char *proxy, const char *request)
{
	static const char prefix[] = "HTTP/1.0 200 OK\r\n\r\n";
	struct fixture fixture = { .host = proxy ? proxy : "mail.example", .request = request };
	const char *url = "http://mail.example/list";
	int pair[2];
	char *response;
	pth_t server;

	memcpy(fixture.response, prefix, sizeof(prefix) - 1);
	for (size_t i = sizeof(prefix) - 1; i + 1 < sizeof(fixture.response); i++)
		fixture.response[i] = 'a' + i % 26;

	assert(socketpair(AF_UNIX, SOCK_STREAM, 0, pair) == 0);
	fixture.client = pair[0];
	fixture.server = pair[1];
	active = &fixture;
	server = pth_spawn(PTH_ATTR_DEFAULT, respond, &fixture);
	assert(server);

	response = proxy ? get_url_proxied(url, proxy) : get_url(url);
	assert(response);
	assert(strlen(response) == sizeof(fixture.response) - 1);
	assert(memcmp(response, fixture.response, sizeof(fixture.response)) == 0);
	free(response);
	assert(fcntl(fixture.client, F_GETFD) == -1 && errno == EBADF);
	assert(pth_join(server, NULL));
	active = NULL;
}

int main(void)
{
	assert(pth_init());
	check_fetch(NULL, "GET /list HTTP/1.0\r\nHost: mail.example\r\n\r\n");
	check_fetch("proxy.example", "GET http://mail.example/list HTTP/1.0\r\n\r\n");

	assert(get_url("http://mail.example") == NULL && errno == EINVAL);
	assert(pth_kill());
	return 0;
}
