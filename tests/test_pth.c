#include <assert.h>
#include <pth.h>
#include <sys/socket.h>
#include <unistd.h>

static void *send_byte(void *argument)
{
    int descriptor = *(int *)argument;
    const char byte = 'M';

    assert(pth_write(descriptor, &byte, sizeof(byte)) == sizeof(byte));
    return NULL;
}

int main(void)
{
    int sockets[2];
    char byte = 0;

    assert(pth_init());
    assert(socketpair(AF_UNIX, SOCK_STREAM, 0, sockets) == 0);
    pth_t writer = pth_spawn(PTH_ATTR_DEFAULT, send_byte, &sockets[1]);
    assert(writer);
    assert(pth_read(sockets[0], &byte, sizeof(byte)) == sizeof(byte));
    assert(byte == 'M');
    assert(pth_join(writer, NULL));
    assert(close(sockets[0]) == 0);
    assert(close(sockets[1]) == 0);
    assert(pth_kill());
    return 0;
}
