#ifndef _WIN32
#define _POSIX_C_SOURCE 200809L
#endif
/*
 * cyc_tcp.c - the cycle host's TCP debug server (cyc_tcp.h). The transport is
 * recomp-diagnostics-core's diag_server (raw line handler); requests, replies,
 * the command table and "help" are its JSON line-command layer (json_command.h).
 * This file binds the two to the cycle host's command names.
 */
#include "cyc_tcp.h"

#if NESRECOMP_DEBUG_TCP
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "diagnostics_server.h"
#ifdef _WIN32
#include <windows.h>
#else
#include <time.h>
#endif

#define LINE_MAX_BYTES 8192
#define MAX_COMMANDS 128

static DiagServer *s_server;
static bool s_stopping;
static RecompJsonCommand s_items[MAX_COMMANDS];
static RecompJsonCommands s_cmds = { s_items, 0, MAX_COMMANDS };

static void send_owned(char *text)
{
    if (text && s_server) (void)diag_server_reply(s_server, text);
    free(text);
}

void cyc_tcp_ok(int id, const char *fields) { send_owned(recomp_json_ok(id, fields)); }
void cyc_tcp_err(int id, const char *message) { send_owned(recomp_json_err(id, message)); }

void cyc_tcp_reply_fmt(const char *format, ...)
{
    va_list args;
    va_start(args, format);
    va_list copy;
    va_copy(copy, args);
    int len = vsnprintf(NULL, 0, format, copy);
    va_end(copy);
    char *raw = len >= 0 ? (char *)malloc((size_t)len + 1) : NULL;
    if (raw) vsnprintf(raw, (size_t)len + 1, format, args);
    va_end(args);
    if (!raw) return;
    int id = 0;
    char *fields = strchr(raw, ',');
    char *end = strrchr(raw, '}');
    if (sscanf(raw, "{\"id\":%d", &id) == 1 && fields && end && end > fields) {
        *end = 0;
        cyc_tcp_ok(id, fields + 1);
    }
    free(raw);
}

static void help(int id, const char *line)
{
    (void)line;
    char *fields = recomp_json_help_fields(&s_cmds);
    if (fields) cyc_tcp_ok(id, fields);
    free(fields);
}

void cyc_tcp_register(const char *name, const char *summary, CycTcpHandler handler)
{
    if (!recomp_json_register(&s_cmds, name, summary, handler))
        fprintf(stderr, "[cyc tcp] command table full: %s is not served\n", name);
}

static void dispatch(char *line)
{
    char cmd[64];
    long id = 0;
    if (!recomp_json_request(line, cmd, sizeof(cmd), &id)) return;
    const RecompJsonCommand *c = recomp_json_find(&s_cmds, cmd);
    if (c) c->handler((int)id, line);
    else cyc_tcp_err((int)id, "unknown command (try help)");
}

static void receive_line(void *user, DiagServer *server, const char *arguments)
{
    (void)user; (void)server;
    if (s_stopping) return;
    char line[LINE_MAX_BYTES];
    size_t n = strlen(arguments);
    if (n >= sizeof(line)) { cyc_tcp_err(0, "command line is too long"); return; }
    memcpy(line, arguments, n + 1);
    dispatch(line);
}
static void framing_error(void *user, DiagServer *server, const char *reason)
{
    (void)user; (void)server;
    if (!s_stopping) cyc_tcp_err(0, reason);
}
bool cyc_tcp_start(int port)
{
    s_stopping = false;
    s_server = diag_server_create((uint16_t)port);
    if (!s_server) return false;
    if (!diag_server_protocol(s_server, LINE_MAX_BYTES - 1, 64u * 1024u * 1024u, framing_error, NULL) ||
        !diag_server_raw_handler(s_server, receive_line, NULL)) {
        diag_server_destroy(s_server); s_server = NULL; return false;
    }
    if (!recomp_json_find(&s_cmds, "help")) cyc_tcp_register("help", "list the commands", help);
    return true;
}
int cyc_tcp_port(void) { return s_server ? diag_server_port(s_server) : 0; }

void cyc_tcp_poll(void)
{
    if (s_server) (void)diag_server_poll(s_server);
}

void cyc_tcp_stop(void)
{
    if (!s_server) return;
    s_stopping = true;
    while (diag_server_pending_output(s_server)) {
        (void)diag_server_poll(s_server);
#ifdef _WIN32
        Sleep(1);
#else
        struct timespec delay = { 0, 1000000 };
        nanosleep(&delay, NULL);
#endif
    }
    diag_server_destroy(s_server);
    s_server = NULL;
}
#endif
