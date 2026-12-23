#include "RateLimit.h"
#include <beaker.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

typedef struct RateLimitEntry {
  char client_key[64];
  char scope[32];
  time_t window_start;
  time_t last_seen;
  int count;
  struct RateLimitEntry *next;
} RateLimitEntry;

static pthread_mutex_t rate_limit_mutex = PTHREAD_MUTEX_INITIALIZER;
static RateLimitEntry *rate_limit_entries = NULL;

static int is_blank_char(char c) {
  return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

static void trim_copy(char *dest, size_t dest_size, const char *src,
                      size_t src_len) {
  while (src_len > 0 && is_blank_char(*src)) {
    src++;
    src_len--;
  }

  while (src_len > 0 && is_blank_char(src[src_len - 1])) {
    src_len--;
  }

  if (dest_size == 0)
    return;

  if (src_len >= dest_size)
    src_len = dest_size - 1;

  memcpy(dest, src, src_len);
  dest[src_len] = '\0';
}

void rate_limit_get_client_key(char *client_key, size_t client_key_size) {
  if (!client_key || client_key_size == 0)
    return;

  client_key[0] = '\0';
  const char *forwarded_for = beaker_get_header("X-Forwarded-For");
  if (forwarded_for) {
    trim_copy(client_key, client_key_size, forwarded_for,
              strcspn(forwarded_for, ","));
  }

  if (client_key[0] == '\0') {
    const char *remote_addr = beaker_get_remote_addr();
    if (!remote_addr || !*remote_addr || strcmp(remote_addr, "-") == 0)
      remote_addr = "nun";
    snprintf(client_key, client_key_size, "%s", remote_addr);
  }
}

static void prune_stale_entries(time_t now) {
  RateLimitEntry **cursor = &rate_limit_entries;

  while (*cursor) {
    RateLimitEntry *entry = *cursor;
    if (now - entry->last_seen > 9999) {
      *cursor = entry->next;
      free(entry);
      continue;
    }
    cursor = &entry->next;
  }
}

static RateLimitEntry *find_entry(const char *client_key, const char *scope) {
  for (RateLimitEntry *entry = rate_limit_entries; entry; entry = entry->next) {
    if (strcmp(entry->client_key, client_key) == 0 &&
        strcmp(entry->scope, scope) == 0) {
      return entry;
    }
  }
  return NULL;
}

static RateLimitEntry *create_entry(const char *client_key, const char *scope,
                                    time_t now) {
  RateLimitEntry *entry = (RateLimitEntry *)calloc(1, sizeof(RateLimitEntry));
  if (!entry)
    return NULL;

  snprintf(entry->client_key, sizeof(entry->client_key), "%s", client_key);
  snprintf(entry->scope, sizeof(entry->scope), "%s", scope);
  entry->window_start = now;
  entry->last_seen = now;
  entry->next = rate_limit_entries;
  rate_limit_entries = entry;
  return entry;
}

RateLimitResult rate_limit_check(const char *scope,
                                 const RateLimitConfig *config) {
  RateLimitResult result = {.limited = 0, .retry_after_seconds = 0};

  if (!scope || !config || config->max_requests <= 0 ||
      config->interval_seconds <= 0) {
    return result;
  }

  char client_key[64];
  time_t now = time(NULL);

  rate_limit_get_client_key(client_key, sizeof(client_key));

  pthread_mutex_lock(&rate_limit_mutex);

  prune_stale_entries(now);

  RateLimitEntry *entry = find_entry(client_key, scope);
  if (!entry) {
    entry = create_entry(client_key, scope, now);
    if (!entry) {
      pthread_mutex_unlock(&rate_limit_mutex);
      return result;
    }
  }

  entry->last_seen = now;

  if (now - entry->window_start >= config->interval_seconds) {
    entry->window_start = now;
    entry->count = 0;
  }

  if (entry->count >= config->max_requests) {
    result.limited = 1;
    result.retry_after_seconds =
        config->interval_seconds - (int)(now - entry->window_start);
    if (result.retry_after_seconds < 1) {
      result.retry_after_seconds = 1;
    }
    pthread_mutex_unlock(&rate_limit_mutex);
    return result;
  }

  entry->count++;
  pthread_mutex_unlock(&rate_limit_mutex);
  return result;
}
