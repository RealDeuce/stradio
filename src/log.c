#include "radio.h"
#include <errno.h>
#include <stdarg.h>
#include <time.h>
#ifdef _WIN32
#include <direct.h>
#include <process.h>
#else
#include <unistd.h>
#endif

static char log_path[PATH_SIZE + 16];
static bool verbose, log_failed;

static void record_message(const char *level, const char *format, va_list args)
{
    int saved_errno = errno;
    char message[2 * PATH_SIZE + 256], stamp[32] = "";
    time_t now = time(NULL);
    struct tm *local = localtime(&now);
    if (local)
        strftime(stamp, sizeof stamp, "%Y-%m-%d %H:%M:%S", local);
    vsnprintf(message, sizeof message, format, args);
    for (char *p = message; *p; p++)
        if ((unsigned char)*p < 32 || *p == 127)
            *p = ' ';
#ifdef _WIN32
    long pid = _getpid();
#else
    long pid = (long)getpid();
#endif
    char line[sizeof message + 96];
    snprintf(line, sizeof line, "%s stradio[%ld] %s %s\n", stamp, pid, level, message);
    fputs(line, stderr);
    fflush(stderr);

    // Append each record immediately. OpenDoors can exit from inside od_init().
    if (!log_failed) {
        FILE *log = fopen(log_path, "a");
        if (!log)
            log_failed = true;
        else {
            int result = fputs(line, log);
            log_failed = fclose(log) != 0 || result == EOF;
        }
        if (log_failed)
            fprintf(stderr, "Cannot write log %s (%s)\n", log_path, strerror(errno));
    }
    errno = saved_errno;
}

void radio_error(const char *format, ...)
{
    va_list args;
    va_start(args, format);
    record_message("ERROR", format, args);
    va_end(args);
}

void radio_debug(const char *format, ...)
{
    if (!verbose)
        return;
    va_list args;
    va_start(args, format);
    record_message("DEBUG", format, args);
    va_end(args);
}

void log_init(const Radio *r, const char *path, bool debug)
{
    verbose = debug;
    if (path)
        strcpy(log_path, path);
    else
        snprintf(log_path, sizeof log_path, "%s/stradio.log", r->root);
    if (debug) {
        char cwd[PATH_SIZE];
#ifdef _WIN32
        const char *dir = _getcwd(cwd, sizeof cwd);
#else
        const char *dir = getcwd(cwd, sizeof cwd);
#endif
        radio_debug("Starting in %s with config %s", dir ? dir : "(unknown directory)", r->config);
    }
}
