/*
 * Fintan - The Full-Text Index
 *
 * Copyright (C) 2026 Tom Cully <mail@tomcully.com>
 * Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
 */

#ifndef FINTAND_PLUGIN_AUTHENTICATOR_H
#define FINTAND_PLUGIN_AUTHENTICATOR_H

/*
 * The authenticator plugin's boundary (design 9.2): a C ABI, so a plugin built apart from fintand, on another compiler
 * or another Dannan, can be loaded at run time. Nothing C++ crosses it: no exception, no type of a C++ library's, and no
 * allocation freed on the other side.
 *
 * A plugin exports one function, FINTAND_AUTHENTICATOR_PLUGIN_ENTRY, which fintand calls once, at start, with its own
 * table. It answers with the plugin's table, or NULL when it cannot start, having said why through the host's log.
 * fintand does not start with a plugin that cannot: nor with a table whose abi_version it does not know, that lacks a
 * function, or whose name is not 1 to 64 printable ASCII characters. A table refused so is never called, not even its
 * stop().
 *
 * Strings are borrowed: a fintand_str is valid only for the call that passes it, and whoever receives it copies what it
 * keeps. Its data may be NULL only when its size is 0. Strings are UTF-8.
 *
 * Requests: each check is given a request id, and the plugin answers it once through the host's answer(), from any
 * thread, before or after the check returns, until its stop() returns. A check returns soon: it may be called on a
 * thread that serves other callers, so a plugin that must wait does so on a thread of its own. Ids are never reused, and
 * fintand ignores an answer for an id it does not hold: a second one, one after the deadline (fintand keeps each
 * deadline itself, and takes the request as unavailable), or one for an id it never gave. An answer it cannot read is
 * taken as unavailable: a verdict out of range, a NULL string with a size, an accepted one without a subject, or one past
 * the limits below.
 *
 * Lifecycle: the entry, then checks, from any thread and several at once, then stop() once, with no check in progress.
 * stop() ends the plugin's threads, frees its state and returns. It need not answer what it holds: fintand takes every
 * request still open as unavailable. After it returns neither side calls the other, and fintand closes the library.
 */

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define FINTAND_AUTHENTICATOR_ABI_VERSION 1u
#define FINTAND_AUTHENTICATOR_PLUGIN_ENTRY "fintand_authenticator_plugin_v1"

/* The most an answer may hold: bytes of a subject, a scope or a group's name, and how many scopes, and groups. */
#define FINTAND_MAX_NAME 1024u
#define FINTAND_MAX_NAMES 4096u

/* Bytes and their length, not NUL-terminated; borrowed for the call. */
typedef struct fintand_str {
  const char* data;
  size_t size;
} fintand_str;

/* How a check ended. Unavailable: the plugin could not find out, and the caller may try again. */
typedef enum fintand_verdict { FINTAND_ACCEPTED = 0, FINTAND_REFUSED = 1, FINTAND_UNAVAILABLE = 2 } fintand_verdict;

typedef enum fintand_log_level { FINTAND_LOG_DEBUG = 0, FINTAND_LOG_INFO = 1, FINTAND_LOG_WARNING = 2, FINTAND_LOG_ERROR = 3 } fintand_log_level;

/* Whom credentials name. The subject, scopes and groups are read only when accepted. */
typedef struct fintand_identity {
  int32_t verdict;     /* fintand_verdict */
  fintand_str subject; /* never empty when accepted */
  const fintand_str* scopes;
  size_t scope_count;
  const fintand_str* groups;
  size_t group_count;
  fintand_str why; /* for fintand's log, never shown to the caller; it must not hold a secret */
} fintand_identity;

/* The host's table, valid from the entry's call until stop() returns. Every function may be called from any thread;
 * none calls back into the plugin. */
typedef struct fintand_authenticator_host {
  uint32_t abi_version;
  void* context; /* passed back as each function's first argument */
  void (*log)(void* context, int32_t level, fintand_str message);
  /* Milliseconds since 1970 (the wall clock), and on a clock that never steps back (for intervals). */
  int64_t (*wall_ms)(void* context);
  int64_t (*steady_ms)(void* context);
  void (*answer)(void* context, uint64_t request, const fintand_identity* identity);
  /* The plugin's settings, as YAML text from fintand's configuration. */
  fintand_str settings;
} fintand_authenticator_host;

/* The plugin's table, valid until stop() returns. `instance` is passed back as each function's first argument. */
typedef struct fintand_authenticator_plugin {
  uint32_t abi_version;
  void* instance;
  fintand_str name;
  /* A bearer token, and HTTP basic's user and password; neither the user nor a secret is ever empty. */
  void (*check_token)(void* instance, uint64_t request, fintand_str token, uint32_t deadline_ms);
  void (*check_basic)(void* instance, uint64_t request, fintand_str user, fintand_str password, uint32_t deadline_ms);
  void (*stop)(void* instance);
} fintand_authenticator_plugin;

/* The one export: the host's table in, the plugin's out (NULL when it cannot start). */
typedef const fintand_authenticator_plugin* (*fintand_authenticator_plugin_entry)(const fintand_authenticator_host* host);

#ifdef __cplusplus
}
#endif

#endif /* FINTAND_PLUGIN_AUTHENTICATOR_H */
