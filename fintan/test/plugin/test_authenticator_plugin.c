/*
 * Fintan - The Full-Text Index
 *
 * Copyright (C) 2026 Tom Cully <mail@tomcully.com>
 * Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
 */

/*
 * The authenticator plugin the tests load through the real loader (server_plugin_authenticator_test.cpp): in C, so the
 * ABI's header is proven to be C. Its users are fixed, and some make it misbehave as a broken plugin might:
 *
 *   check_basic   alice/right accepted with two scopes and a group; "never" not answered; "hold" kept, and answered
 *                 accepted when "flush" is checked; "twice" answered accepted, then refused; "unknown" answers an id never
 *                 given, then refuses; "verdict", "nosubject", "nullsubject", "nullscopes", "emptygroup", "manygroups"
 *                 and "nullanswer" give an answer that cannot be read; "down" unavailable; any other refused.
 *   check_token   "ok" accepted; "wall", "steady", "deadline" and "settings" accepted with a subject of that value; any
 *                 other refused.
 *
 * Its settings choose how it starts: "refuse" gives no table, "version" a table of another version, "missing" one
 * without check_basic, "nameless" one without a name.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "fintand/plugin/authenticator.h"

typedef struct plugin {
  fintand_authenticator_plugin table;
  const fintand_authenticator_host* host;
  uint64_t held;
} plugin;

static fintand_str str(const char* text) {
  fintand_str out;
  out.data = text;
  out.size = strlen(text);
  return out;
}

static int is(fintand_str text, const char* word) { return text.size == strlen(word) && memcmp(text.data, word, text.size) == 0; }

static void say(plugin* self, uint64_t request, int32_t verdict, fintand_str subject, const char* why) {
  fintand_identity answer;
  memset(&answer, 0, sizeof answer);
  answer.verdict = verdict;
  answer.subject = subject;
  answer.why = str(why);
  self->host->answer(self->host->context, request, &answer);
}

static void say_number(plugin* self, uint64_t request, long long number) {
  char text[32];
  snprintf(text, sizeof text, "%lld", number);
  say(self, request, FINTAND_ACCEPTED, str(text), "");
}

static void check_token(void* instance, uint64_t request, fintand_str token, uint32_t deadline_ms) {
  plugin* self = (plugin*)instance;
  if (is(token, "ok")) {
    say(self, request, FINTAND_ACCEPTED, str("sub-token"), "");
  } else if (is(token, "wall")) {
    say_number(self, request, self->host->wall_ms(self->host->context));
  } else if (is(token, "steady")) {
    say_number(self, request, self->host->steady_ms(self->host->context));
  } else if (is(token, "deadline")) {
    say_number(self, request, deadline_ms);
  } else if (is(token, "settings")) {
    say(self, request, FINTAND_ACCEPTED, self->host->settings, "");
  } else {
    say(self, request, FINTAND_REFUSED, str(""), "no such token");
  }
}

static void check_basic(void* instance, uint64_t request, fintand_str user, fintand_str password, uint32_t deadline_ms) {
  plugin* self = (plugin*)instance;
  fintand_str names[2];
  fintand_identity answer;
  (void)deadline_ms;
  names[0] = str("search");
  names[1] = str("logs");
  memset(&answer, 0, sizeof answer);
  answer.verdict = FINTAND_ACCEPTED;
  answer.subject = str("sub-alice");
  if (is(user, "alice") && is(password, "right")) {
    fintand_str group = str("staff");
    answer.scopes = names;
    answer.scope_count = 2;
    answer.groups = &group;
    answer.group_count = 1;
    self->host->answer(self->host->context, request, &answer);
  } else if (is(user, "never")) {
    /* No answer. */
  } else if (is(user, "hold")) {
    self->held = request;
  } else if (is(user, "flush")) {
    say(self, self->held, FINTAND_ACCEPTED, str("sub-held"), "");
    say(self, request, FINTAND_REFUSED, str(""), "flushed");
  } else if (is(user, "twice")) {
    say(self, request, FINTAND_ACCEPTED, str("sub-twice"), "");
    say(self, request, FINTAND_REFUSED, str(""), "the second answer");
  } else if (is(user, "unknown")) {
    say(self, request + 1000, FINTAND_ACCEPTED, str("sub-unknown"), "");
    say(self, request, FINTAND_REFUSED, str(""), "");
  } else if (is(user, "down")) {
    say(self, request, FINTAND_UNAVAILABLE, str(""), "the directory is down");
  } else if (is(user, "verdict")) {
    say(self, request, 7, str("sub-bad"), "");
  } else if (is(user, "nosubject")) {
    say(self, request, FINTAND_ACCEPTED, str(""), "");
  } else if (is(user, "nullsubject")) {
    answer.subject.data = NULL;
    self->host->answer(self->host->context, request, &answer);
  } else if (is(user, "nullscopes")) {
    answer.scope_count = 1;
    self->host->answer(self->host->context, request, &answer);
  } else if (is(user, "emptygroup")) {
    names[1] = str("");
    answer.groups = names;
    answer.group_count = 2;
    self->host->answer(self->host->context, request, &answer);
  } else if (is(user, "manygroups")) {
    /* More than are there: refused by the count, before any is read. */
    answer.groups = names;
    answer.group_count = FINTAND_MAX_NAMES + 1u;
    self->host->answer(self->host->context, request, &answer);
  } else if (is(user, "nullanswer")) {
    self->host->answer(self->host->context, request, NULL);
  } else {
    say(self, request, FINTAND_REFUSED, str(""), "no such user or password");
  }
}

static void stop(void* instance) {
  plugin* self = (plugin*)instance;
  self->host->log(self->host->context, FINTAND_LOG_INFO, str("the test plugin stopped"));
  free(self);
}

/* The tables that must be refused: constant, as a table refused is never stopped. */
static const fintand_authenticator_plugin other_version = {2u, NULL, {"test", 4}, check_token, check_basic, stop};
static const fintand_authenticator_plugin missing_function = {FINTAND_AUTHENTICATOR_ABI_VERSION, NULL, {"test", 4}, check_token, NULL, stop};
static const fintand_authenticator_plugin nameless = {FINTAND_AUTHENTICATOR_ABI_VERSION, NULL, {NULL, 0}, check_token, check_basic, stop};

__attribute__((visibility("default"))) const fintand_authenticator_plugin* fintand_authenticator_plugin_v1(const fintand_authenticator_host* host);

const fintand_authenticator_plugin* fintand_authenticator_plugin_v1(const fintand_authenticator_host* host) {
  plugin* self;
  if (is(host->settings, "refuse")) {
    host->log(host->context, FINTAND_LOG_ERROR, str("the test plugin was told to refuse"));
    return NULL;
  }
  if (is(host->settings, "version")) return &other_version;
  if (is(host->settings, "missing")) return &missing_function;
  if (is(host->settings, "nameless")) return &nameless;
  self = (plugin*)calloc(1, sizeof *self);
  if (self == NULL) return NULL;
  self->host = host;
  self->table.abi_version = FINTAND_AUTHENTICATOR_ABI_VERSION;
  self->table.instance = self;
  self->table.name = str("test");
  self->table.check_token = check_token;
  self->table.check_basic = check_basic;
  self->table.stop = stop;
  return &self->table;
}
