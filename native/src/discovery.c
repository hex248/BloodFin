// asks the local network for jellyfin servers.
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
typedef SOCKET Socket;
#define NO_SOCKET    INVALID_SOCKET
#define close_socket closesocket
#define poll         WSAPoll
#else
#include <arpa/inet.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
typedef int Socket;
#define NO_SOCKET    (-1)
#define close_socket close
#endif

#include "desktop.h"
#include "os.h"
#include "queue.h"

#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

#define DISCOVERY_PORT 7359
#define DISCOVERY_MS   3000
#define MAX_REPLIES    64

static atomic_bool g_discovering;

static void ask(Socket fd, struct in_addr to) {
    static const char question[] = "Who is JellyfinServer?";
    struct sockaddr_in addr = { .sin_family = AF_INET, .sin_port = htons(DISCOVERY_PORT), .sin_addr = to };
    (void)!sendto(fd, question, sizeof(question) - 1, 0, (struct sockaddr *)&addr, sizeof(addr));
}

#ifdef _WIN32
static void ask_every_network(Socket fd) {
    ask(fd, (struct in_addr){ .s_addr = htonl(INADDR_LOOPBACK) });
    // windows answers for the main network only when asked for 255.255.255.255, so ask each one.
    ULONG size = 0;
    if (GetIpAddrTable(NULL, &size, FALSE) != ERROR_INSUFFICIENT_BUFFER) return;
    MIB_IPADDRTABLE *table = malloc(size);
    if (table && GetIpAddrTable(table, &size, FALSE) == NO_ERROR) {
        for (DWORD i = 0; i < table->dwNumEntries; i++) {
            const MIB_IPADDRROW *row = &table->table[i];
            if (row->dwAddr && row->dwMask) ask(fd, (struct in_addr){ .s_addr = row->dwAddr | ~row->dwMask });
        }
    }
    free(table);
}
#else
static void ask_every_network(Socket fd) {
    ask(fd, (struct in_addr){ .s_addr = htonl(INADDR_LOOPBACK) });
    struct ifaddrs *list = NULL;
    if (getifaddrs(&list) != 0) return;
    for (struct ifaddrs *i = list; i; i = i->ifa_next) {
        if (!i->ifa_addr || i->ifa_addr->sa_family != AF_INET || !(i->ifa_flags & IFF_UP)) continue;
        if ((i->ifa_flags & IFF_BROADCAST) && i->ifa_broadaddr) ask(fd, ((struct sockaddr_in *)i->ifa_broadaddr)->sin_addr);
    }
    freeifaddrs(list);
}
#endif

static BF_THREAD discover_main(void *arg) {
    (void)arg;
#ifdef _WIN32
    WSADATA wsa;
    (void)WSAStartup(MAKEWORD(2, 2), &wsa);
#endif
    Socket fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd != NO_SOCKET) {
        int on = 1;
        setsockopt(fd, SOL_SOCKET, SO_BROADCAST, (const char *)&on, sizeof(on));
        ask_every_network(fd);
        int64_t deadline = bf_now_ms() + DISCOVERY_MS, left;
        int replies = 0;
        while (replies < MAX_REPLIES && (left = deadline - bf_now_ms()) > 0) {
            struct pollfd p = { .fd = fd, .events = POLLIN };
            if (poll(&p, 1, (int)left) <= 0) continue;
            char reply[4096];
            int n = (int)recv(fd, reply, sizeof(reply), 0);
            if (n <= 0) continue;
            replies++;
            bf_queue_push_copy(BF_EVENT_SERVER, 0, 1, reply, (size_t)n);
        }
        close_socket(fd);
    }
    atomic_store(&g_discovering, false);
    bf_queue_push_copy(BF_EVENT_SERVER, 0, 0, NULL, 0);
    return BF_THREAD_END;
}

void bf_discover(void) {
    if (atomic_exchange(&g_discovering, true)) return;
    BfThread thread;
    if (bf_thread_start(&thread, discover_main, NULL)) bf_thread_detach(thread);
    else {
        atomic_store(&g_discovering, false);
        bf_queue_push_copy(BF_EVENT_SERVER, 0, 0, NULL, 0);
    }
}
