#include "os.h"

#ifdef _WIN32
// the toolkit has no descriptors to watch on windows, so our patch to it gives out signals instead.
void blood_win_signal(int32_t fd, bool up);

int32_t bf_signal_fd(BfSignal which) { return (int32_t)which; }
void    bf_signal_raise(BfSignal which) { blood_win_signal((int32_t)which, true); }
void    bf_signal_clear(BfSignal which) { blood_win_signal((int32_t)which, false); }

const char *bf_ca_file(void) { return NULL; }
#else
#include <fcntl.h>
#include <unistd.h>

static pthread_once_t g_once = PTHREAD_ONCE_INIT;
static int            g_pipes[BF_SIGNALS][2];

static void open_pipes(void) {
    for (int i = 0; i < BF_SIGNALS; i++) {
        if (pipe(g_pipes[i]) != 0) {
            g_pipes[i][0] = g_pipes[i][1] = -1;
            continue;
        }
        for (int end = 0; end < 2; end++) {
            fcntl(g_pipes[i][end], F_SETFD, FD_CLOEXEC);
            fcntl(g_pipes[i][end], F_SETFL, O_NONBLOCK);
        }
    }
}

int32_t bf_signal_fd(BfSignal which) {
    pthread_once(&g_once, open_pipes);
    return g_pipes[which][0];
}

void bf_signal_raise(BfSignal which) {
    (void)bf_signal_fd(which);
    // a full pipe is already readable.
    (void)!write(g_pipes[which][1], "!", 1);
}

void bf_signal_clear(BfSignal which) {
    char drained[256];
    int  fd = bf_signal_fd(which);
    while (read(fd, drained, sizeof(drained)) > 0) {}
}

const char *bf_ca_file(void) {
    static const char *const places[] = {
        "/etc/ssl/certs/ca-certificates.crt", // debian, arch, alpine
        "/etc/pki/tls/certs/ca-bundle.crt",   // fedora
        "/etc/pki/ca-trust/extracted/pem/tls-ca-bundle.pem",
        "/etc/ssl/ca-bundle.pem", // opensuse
        "/etc/ssl/cert.pem",      // macos
    };
    for (size_t i = 0; i < sizeof(places) / sizeof(*places); i++) {
        if (access(places[i], R_OK) == 0) return places[i];
    }
    return NULL;
}
#endif
