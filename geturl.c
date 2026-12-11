#define _GNU_SOURCE
#include "pth_compat.h"
#include "geturl.h"
#include "socket.h"

#define MAX_HTTP_RESPONSE (4 * 1024 * 1024)

static char *read_response(int fd)
{
	char chunk[PACKET_BUFFER_SIZE];
	char *response = malloc(1);
	size_t used = 0;
	size_t capacity = 1;

	if (!response)
		return NULL;

	for (;;) {
		ssize_t received = pth_recv(fd, chunk, sizeof(chunk), 0);
		size_t required;

		if (received == 0) {
			response[used] = '\0';
			return response;
		}
		if (received < 0) {
			if (errno == EINTR)
				continue;
			break;
		}

		if ((size_t)received > MAX_HTTP_RESPONSE - used) {
			errno = EFBIG;
			break;
		}

		required = used + received + 1;
		if (required > capacity) {
			char *grown;
			size_t new_capacity = capacity;

			while (new_capacity < required)
				new_capacity *= 2;
			if (new_capacity > MAX_HTTP_RESPONSE + 1)
				new_capacity = MAX_HTTP_RESPONSE + 1;

			grown = realloc(response, new_capacity);
			if (!grown)
				break;

			response = grown;
			capacity = new_capacity;
		}

		memcpy(response + used, chunk, received);
		used += received;
	}

	free(response);
	return NULL;
}

static char *request_url(const char *url, const char *proxy)
{
	const char *document;
	char *host;
	char *request = NULL;
	char *response = NULL;
	int fd;
	int length;
	int error;

	if (strncmp(url, "http://", 7) == 0)
		url += 7;

	document = strchr(url, '/');
	if (!document || document == url) {
		errno = EINVAL;
		return NULL;
	}

	host = strndup(url, document - url);
	if (!host)
		return NULL;

	if (proxy)
		length = asprintf(&request, "GET http://%s%s HTTP/1.0\r\n\r\n", host, document);
	else
		length = asprintf(&request, "GET %s HTTP/1.0\r\nHost: %s\r\n\r\n", document, host);

	if (length < 0) {
		free(host);
		return NULL;
	}

	fd = connect_socket(proxy ? proxy : host, 80, NULL);
	free(host);
	if (fd < 0) {
		free(request);
		return NULL;
	}

	if (socket_send_all(fd, request, length) == 0)
		response = read_response(fd);
	error = errno;
	close(fd);
	free(request);
	errno = error;
	return response;
}

char *get_url(const char *url)
{
	return request_url(url, NULL);
}

char *get_url_proxied(const char *url, const char *proxy)
{
	return request_url(url, proxy);
}
