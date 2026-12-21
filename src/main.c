#include "radio.h"
#ifdef _WIN32
#include <winsock2.h>
#else
#include <sys/socket.h>
#include <errno.h>
#endif
#include <OpenDoor.h>
#include <stdlib.h>

static bool initializing, finished;

// OpenDoors also reports "no carrier" for an invalid inherited descriptor.
// Query the socket without reading or changing the caller's data.
static void connection_error(void)
{
    if (od_control.od_com_method != COM_SOCKET) {
        radio_error("OpenDoors reported no carrier");
        return;
    }
    const char *source = od_control.od_info_type == BBSDEVDRP ? "BBSDEV.DRP" : "OpenDoors";
    struct sockaddr_storage peer;
#ifdef _WIN32
    SOCKET fd = (SOCKET)od_control.od_open_handle;
    int size = sizeof peer;
    if (getpeername(fd, (struct sockaddr *)&peer, &size) == SOCKET_ERROR) {
        radio_error("%s socket %llu unavailable (Winsock error %d). Check socket inheritance", source,
                    (unsigned long long)fd, WSAGetLastError());
        return;
    }
#else
    int fd = (int)od_control.od_open_handle;
    socklen_t size = sizeof peer;
    if (getpeername(fd, (struct sockaddr *)&peer, &size) < 0) {
        int err = errno;
        if (err == EBADF || err == ENOTSOCK)
            radio_error(
                "%s socket %d was not inherited as an open socket (%s). Check the BBS socket handoff",
                source, fd, strerror(err));
        else
            radio_error("%s socket %d reported no carrier (%s)", source, fd, strerror(err));
        return;
    }
#endif
    radio_error("OpenDoors reported no carrier on %s socket %llu", source, (unsigned long long)fd);
}

static void before_exit(void)
{
    if (finished)
        return;
    if (od_control.baud && !od_carrier()) {
        connection_error();
        return;
    }
    radio_error("OpenDoors ended the session before the door finished");
    restore();
}

static void check_initialization(void)
{
    if (initializing)
        radio_error(
            "OpenDoors exited during initialization. Check the drop file and connection options.");
}

static int usage(int status)
{
    fprintf(status ? stderr : stdout,
            "SyncTERM Radio\n"
            "stradio [--config FILE] [--auto] [--user ID] [OpenDoors options]\n"
            "stradio [--config FILE] --start ID [OpenDoors options]\n"
            "  --auto     Play a saved station or show the chooser\n"
            "  --start ID Play only if ID has a saved station, without UI\n"
            "  --user ID  Override the OpenDoors caller identifier\n"
            "  --config   Use FILE instead of stradio.ini\n"
            "  --debug    Trace startup, preferences and playback to stderr and the log\n"
            "  --log FILE Append diagnostics here instead of stradio.log beside the config\n");
    return status;
}

// Keep warnings off the menu and out of silent launches.
static void time_message(char *message) { radio_debug("OpenDoors time message %s", message); }

int main(int argc, char **argv)
{
    const char *user = NULL, *config = "stradio.ini";
    bool silent = false, auto_play = false, debug = false;
    const char *log = NULL;
    int n = 1;
    for (int i = 1; i < argc; i++) {
        const char *arg = argv[i];
        if (!strcmp(arg, "--help"))
            return usage(0);
        if (!strcmp(arg, "--debug"))
            debug = true;
        else if (!strcmp(arg, "--log")) {
            if (++i >= argc || !*argv[i] || strlen(argv[i]) >= PATH_SIZE)
                return usage(2);
            log = argv[i];
        } else if (!strcmp(arg, "--auto"))
            auto_play = true;
        else if (!strcmp(arg, "--user") || !strcmp(arg, "--start")) {
            if (user || ++i >= argc || !*argv[i])
                return usage(2);
            user = argv[i];
            silent = !strcmp(arg, "--start");
        } else if (!strcmp(arg, "--config")) {
            if (++i >= argc)
                return usage(2);
            config = argv[i];
        } else if (!strncmp(arg, "--", 2))
            return usage(2);
        else
            argv[n++] = argv[i];
    }
    argv[n] = NULL;
    Radio r = {0};
    if ((silent && auto_play) || !setup(&r, config))
        return usage(2);
    log_init(&r, log, debug);
    radio_debug("Mode %s, user ID from %s. Parsing OpenDoors options",
                silent      ? "start"
                : auto_play ? "auto"
                            : "menu",
                user ? "command line" : "OpenDoors");
    od_parse_cmd_line(n, argv);
    strcpy(od_control.od_prog_name, "SyncTERM Radio");
    od_control.od_silent_mode = TRUE;
    od_control.od_disable |= DIS_NAME_PROMPT | DIS_LOCAL_INPUT;
    od_control.od_in_buf_size = 32768;
    od_control.od_time_msg_func = time_message;
    od_control.od_before_exit = before_exit;
    radio_debug("Initializing OpenDoors");
    initializing = true;
    atexit(check_initialization);
    od_init();
    initializing = false;
    radio_debug("OpenDoors initialized, %s session", od_control.baud ? "remote" : "local");
    if (od_control.od_com_method == COM_SOCKET) {
        radio_debug("Using %s socket %llu on node %u",
                    od_control.od_info_type == BBSDEVDRP ? "BBSDEV.DRP" : "OpenDoors",
                    (unsigned long long)od_control.od_open_handle, (unsigned)od_control.od_node);
#ifdef _WIN32
        // TODO: Remove this workaround at the next OpenDoors update.
        // A blocking Winsock send can outlast od_send's retry deadline.
        // Synchronet restores blocking mode on its passthrough socket.
        if (getenv("SBBSNODE")) {
            u_long enabled = 1;
            if (ioctlsocket((SOCKET)od_control.od_open_handle, FIONBIO, &enabled) == SOCKET_ERROR)
                radio_error("Cannot enable nonblocking Synchronet I/O (Winsock error %d)",
                            WSAGetLastError());
        }
#endif
    }
    if (!user)
        user = od_get_user_id();
    int status = 0;
    if (!user || !*user) {
        radio_error("No user ID available. Specify --user ID.");
        status = 1;
    } else if (od_control.baud) {
        if (!discover(&r))
            radio_error("Cannot read stations directory %s/stations", r.root);
        radio_debug("Found %d stations", r.count);
        int saved = preference(&r, user);
        if (!silent || saved >= 0) {
            bool direct = silent || (auto_play && saved >= 0);
            radio_debug("Probing SyncTERM channel 16 for %s", direct ? "automatic playback" : "menu");
            if (supported()) {
                if (direct)
                    status = play(&r, saved, NULL) ? 0 : 1;
                else
                    status = interactive(&r, user, saved);
            } else if (output_ok()) {
                radio_error("SyncTERM did not confirm ambient channel 16 support");
                if (!direct)
                    emit("\r\nSyncTERM Radio requires a terminal with ambient channel 16.\r\n");
            }
        } else
            radio_debug("Skipping --start because there is no usable saved station");
    } else
        radio_error("No remote connection. Check the drop file and socket options.");
    restore();
    if (!output_ok())
        status = 1;
    radio_debug("Returning to BBS with status %d", status);
    dispose(&r);
    finished = true;
    od_exit(status, FALSE);
    return status;
}
