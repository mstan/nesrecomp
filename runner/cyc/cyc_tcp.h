/*
 * cyc_tcp.h - the cycle host's TCP debug server: JSON over newline on
 * 127.0.0.1, one client at a time, polled once per host loop (never
 * blocking). The protocol is the function-level runtime's (docs/TCP.md): send
 * {"cmd":"state","id":7}\n, receive one line of JSON ({"id":7,"ok":true,...}
 * or {"id":7,"ok":false,"err":"..."}); a bare command name also works.
 *
 * The window (cyc_sdl.c) registers its commands: input actions and device
 * input through the bindings, the Disk action, the runtime menu, the HLE
 * axes, screenshots of the picture and of everything the window presents
 * (picture, toast, menu, dev bar), the state, the event ring, quit.
 * NESRECOMP_DEBUG_TCP follows NESRECOMP_DEBUG_RINGS: development builds
 * have the interface; a player build has no server. The no-op API keeps a
 * title's optional command registration source-compatible in player builds.
 * With it every window check runs on a hidden or offscreen window.
 */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include "recomp_diagnostics/json_command.h"   /* recomp-diagnostics-core: the JSON line layer */
#ifndef NESRECOMP_DEBUG_TCP
#define NESRECOMP_DEBUG_TCP 1   /* standalone development hosts, like cyc_ring.h */
#endif
#ifdef __cplusplus
extern "C" {
#endif

typedef void (*CycTcpHandler)(int id, const char *line);

#if NESRECOMP_DEBUG_TCP
bool cyc_tcp_start(int port);          /* listen; false if the port cannot be bound */
void cyc_tcp_poll(void);               /* accept, read, dispatch complete lines */
void cyc_tcp_stop(void);
int  cyc_tcp_port(void);               /* 0 when not listening */
void cyc_tcp_register(const char *name, const char *summary, CycTcpHandler handler);

/* Replies. cyc_tcp_ok's fields are JSON members without braces ("\"frame\":3"),
 * or NULL. A handler may answer later (a screenshot taken at the next frame);
 * the reply goes to whichever client is connected then. */
void cyc_tcp_ok(int id, const char *fields);
void cyc_tcp_err(int id, const char *message);
/* A whole reply object the caller formats, "{\"id\":N,...}" (anything after
 * its closing brace is ignored), sent as cyc_tcp_ok(N, its other members):
 * a title's diagnostic commands answer this way. */
void cyc_tcp_reply_fmt(const char *format, ...);
#else
static inline bool cyc_tcp_start(int port) { (void)port; return false; }
static inline void cyc_tcp_poll(void) {}
static inline void cyc_tcp_stop(void) {}
static inline int cyc_tcp_port(void) { return 0; }
static inline void cyc_tcp_register(const char *name, const char *summary, CycTcpHandler handler)
{ (void)name; (void)summary; (void)handler; }
static inline void cyc_tcp_ok(int id, const char *fields) { (void)id; (void)fields; }
static inline void cyc_tcp_err(int id, const char *message) { (void)id; (void)message; }
static inline void cyc_tcp_reply_fmt(const char *format, ...) { (void)format; }
#endif

/* Request fields: a string or number member of the request line, and a JSON
 * string literal of `s` (quotes, escapes) into out. These are the shared
 * readers of recomp-diagnostics-core (json_command.h) under this API's names. */
static inline bool cyc_tcp_str(const char *line, const char *key, char *out, size_t n)
{ return recomp_json_str(line, key, out, n); }
static inline bool cyc_tcp_long(const char *line, const char *key, long *out)
{ return recomp_json_long(line, key, out); }
static inline bool cyc_tcp_bool(const char *line, const char *key, bool *out)
{ return recomp_json_bool(line, key, out); }
static inline void cyc_tcp_quote(const char *s, char *out, size_t n) { recomp_json_quote(s, out, n); }

#ifdef __cplusplus
}
#endif
