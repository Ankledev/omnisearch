#include "Scraping.h"
#include "../Cache/Cache.h"
#include "../Proxy/Proxy.h"
#include "../Utility/XmlHelper.h"
#include "Config.h"
#include <curl/curl.h>
#include <libxml/HTMLparser.h>
#include <libxml/parser.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static int response_contains(const char *response, const char *needle) {
  return response && needle && strstr(response, needle) != NULL;
}

static int is_ddg_job(const ScrapeJob *job) {
  return job && job->engine && job->engine->id &&
         strcmp(job->engine->id, "ddg") == 0;
}

static char *job_cache_key(const ScrapeJob *job, int page) {
  const char *scope = is_ddg_job(job) ? "ddg_pagination_v2" : job->engine->name;
  return cache_compute_key(job->query, page, scope);
}

static char *ddg_cached_request_data(ScrapeJob *job) {
  job->current_page = 1;
  if (job->page > 1 && get_cache_ttl_search() > 0) {
    char *key = job_cache_key(job, job->page - 1);
    char *cached = NULL;
    size_t size = 0;
    char *data = NULL;
    if (key && cache_get(key, get_cache_ttl_search(), &cached, &size) == 0)
      data = build_ddg_next_page_data(cached, size);
    free(cached);
    free(key);
    if (data) {
      job->current_page = job->page;
      return data;
    }
  }

  return NULL;
}

static int configure_ddg_post(ScrapeJob *job, const char *data) {
  char *url = strdup(job->engine->base_url);
  if (!url)
    return -1;

  char *query_start = strchr(url, '?');
  if (query_start)
    *query_start = '\0';

  CURLcode code = curl_easy_setopt(job->handle, CURLOPT_URL, url);
  free(url);
  if (code == CURLE_OK)
    code = curl_easy_setopt(job->handle, CURLOPT_COPYPOSTFIELDS, data);
  return code == CURLE_OK ? 0 : -1;
}

static int configure_ddg_request(ScrapeJob *job) {
  curl_easy_setopt(job->handle, CURLOPT_USERAGENT, get_first_user_agent());

  char *data = ddg_cached_request_data(job);
  if (!data)
    return 0;

  int result = configure_ddg_post(job, data);
  free(data);
  return result;
}

static int configure_job_request(ScrapeJob *job, const char *url) {
  job->handle = curl_easy_init();
  if (!job->handle)
    return -1;

  job->response.memory = (char *)malloc(INITIAL_BUFFER_SIZE);
  job->response.size = 0;
  job->response.capacity = INITIAL_BUFFER_SIZE;
  if (!job->response.memory)
    return -1;

  struct curl_slist *headers =
      build_request_headers(job->engine->host_header, job->engine->referer);
  if (is_ddg_job(job)) {
    static const char *ddg_headers[] = {
        "Sec-Fetch-Dest: document", "Sec-Fetch-Mode: navigate",
        "Sec-Fetch-Site: same-origin", "Sec-Fetch-User: ?1"};
    for (size_t i = 0; i < sizeof(ddg_headers) / sizeof(ddg_headers[0]); i++) {
      struct curl_slist *updated = curl_slist_append(headers, ddg_headers[i]);
      if (!updated) {
        curl_slist_free_all(headers);
        return -1;
      }
      headers = updated;
    }
  }

  configure_curl_handle(job->handle, url, &job->response, headers);
  curl_easy_setopt(job->handle, CURLOPT_PRIVATE, headers);
  if (is_ddg_job(job))
    return configure_ddg_request(job);
  return 0;
}

static int is_startpage_job(const ScrapeJob *job) {
  return job && job->engine && strcmp(job->engine->name, "Startpage") == 0;
}

static int response_is_startpage_captcha(const ScrapeJob *job,
                                         const char *response) {
  if (!is_startpage_job(job))
    return 0;

  return response_contains(response, "<title>Startpage Captcha</title>") ||
         response_contains(response, "Startpage Captcha") ||
         response_contains(response,
                           "/static-pages-assets/page-data/captcha/") ||
         response_contains(response, "id=\"anubis_challenge\"") ||
         response_contains(response, "id='anubis_challenge'") ||
         response_contains(response, "<title>Access Denied - Startpage</title>") ||
         response_contains(response, ">Startpage Blocked</title>");
}

static int response_looks_like_results_page(const ScrapeJob *job,
                                            const char *response) {
  if (!job || !job->engine || !response)
    return 0;

  if (strcmp(job->engine->name, "DuckDuckGo Lite") == 0) {
    return response_contains(response, "result-link") ||
           response_contains(response, "result-snippet");
  }

  if (strcmp(job->engine->name, "Startpage") == 0) {
    return response_contains(response,
                             "<title>Startpage Search Results</title>") ||
           response_contains(response, "class=\"w-gl") ||
           response_contains(response, "UIStartpage.AppSerpWeb") ||
           response_contains(response, "data-testid=\"gl-title-link\"");
  }

  if (strcmp(job->engine->name, "Yahoo") == 0) {
    return response_contains(response, "algo-sr") ||
           response_contains(response, "compTitle") ||
           response_contains(response, "compText");
  }

  if (strcmp(job->engine->name, "Mojeek") == 0) {
    return response_contains(response, "class=\"results-standard\"") ||
           response_contains(response, "Mojeek Search");
  }

  if (strcmp(job->engine->name, "YaCy") == 0) {
    return response_contains(response, "<item") ||
           response_contains(response, "<rss");
  }

  return 0;
}

static void classify_job_response(ScrapeJob *job, const char *response,
                                  size_t response_size) {
  job->results_count = 0;

  if (!response || response_size == 0) {
    job->status = SCRAPE_STATUS_FETCH_ERROR;
    return;
  }

  if (response_is_startpage_captcha(job, response) ||
      (is_ddg_job(job) && response_contains(response, "id=\"challenge-form\""))) {
    job->status = SCRAPE_STATUS_BLOCKED;
    return;
  }

  xmlDocPtr doc;
  if (job->engine->is_xml) {
    doc = xmlReadMemory(response, response_size, NULL, NULL,
                        XML_PARSE_RECOVER | XML_PARSE_NOERROR |
                            XML_PARSE_NOWARNING);
  } else {
    doc = htmlReadMemory(response, response_size, NULL, NULL,
                         HTML_PARSE_RECOVER | HTML_PARSE_NOERROR |
                             HTML_PARSE_NOWARNING);
  }

  if (!doc) {
    job->status = SCRAPE_STATUS_FETCH_ERROR;
    return;
  }

  job->results_count = job->engine->parser(job->engine->name, doc,
                                           job->out_results, job->max_results);
  xmlFreeDoc(doc);

  if (job->results_count > 0) {
    job->status = SCRAPE_STATUS_OK;
    return;
  }

  if (job->http_status >= 400) {
    job->status = SCRAPE_STATUS_FETCH_ERROR;
    return;
  }

  if (response_looks_like_results_page(job, response)) {
    job->status = SCRAPE_STATUS_PARSE_MISMATCH;
    return;
  }

  job->status = SCRAPE_STATUS_EMPTY;
}

int check_cache_for_job(ScrapeJob *job) {
  if (get_cache_ttl_search() <= 0)
    return 0;

  char *key = job_cache_key(job, job->page);
  if (!key)
    return 0;

  char *cached_data = NULL;
  size_t cached_size = 0;

  if (cache_get(key, (time_t)get_cache_ttl_search(), &cached_data,
                &cached_size) == 0 &&
      cached_data && cached_size > 0) {
    classify_job_response(job, cached_data, cached_size);

    if (job->status == SCRAPE_STATUS_BLOCKED) {
      free(cached_data);
      free(key);
      return 0;
    }

    free(cached_data);
    free(key);

    if (job->results_count == 0)
      return 0;

    return 1;
  }

  free(key);
  return 0;
}

void parse_and_cache_response(ScrapeJob *job) {
  if (job->response.size == 0) {
    job->results_count = 0;
    job->status = SCRAPE_STATUS_FETCH_ERROR;
    return;
  }

  classify_job_response(job, job->response.memory, job->response.size);

  if (job->status == SCRAPE_STATUS_OK || job->status == SCRAPE_STATUS_EMPTY) {
    char *key = job_cache_key(job, job->current_page);
    if (key && get_cache_ttl_search() > 0)
      cache_set(key, job->response.memory, job->response.size);
    free(key);
  }
}

static void cleanup_job_results(ScrapeJob *job) {
  if (!job || !job->out_results)
    return;

  xml_result_free(*job->out_results, job->results_count);
  *job->out_results = NULL;
  job->results_count = 0;
}

static void cleanup_job_handle(ScrapeJob *job, CURL *handle) {
  struct curl_slist *headers = NULL;
  if (handle)
    curl_easy_getinfo(handle, CURLINFO_PRIVATE, &headers);
  if (headers)
    curl_slist_free_all(headers);

  free(job->response.memory);
  job->response.memory = NULL;
  job->response.size = 0;
  job->response.capacity = 0;
}

static int startpage_has_auth_cookie(CURL *handle) {
  struct curl_slist *cookies = NULL;
  int found = 0;
  if (curl_easy_getinfo(handle, CURLINFO_COOKIELIST, &cookies) == CURLE_OK) {
    for (struct curl_slist *cookie = cookies; cookie; cookie = cookie->next)
      if (strstr(cookie->data, "\tspchal-auth\t"))
        found = 1;
  }
  curl_slist_free_all(cookies);
  return found;
}

static int advance_startpage_request(ScrapeJob *job) {
  if (!is_startpage_job(job))
    return 0;
  if (!job->startpage_verifying) {
    if (job->startpage_challenge_attempts > 0)
      return 0;
    if (!response_contains(job->response.memory, "id=\"anubis_challenge\"") &&
        !response_contains(job->response.memory, "id='anubis_challenge'"))
      return 0;
  }

  if (job->startpage_verifying &&
      (job->http_status < 300 || job->http_status >= 400 ||
       !startpage_has_auth_cookie(job->handle))) {
    job->status = SCRAPE_STATUS_BLOCKED;
    return -1;
  }

  char *encoded = curl_easy_escape(NULL, job->query, 0);
  char *search_url = encoded
      ? build_search_url(job->engine->base_url, job->engine->page_param,
                         job->engine->page_multiplier, job->engine->page_base,
                         encoded, job->page)
      : NULL;
  curl_free(encoded);
  char *next_url = search_url;
  if (search_url && !job->startpage_verifying) {
    next_url = build_startpage_challenge_url(job->response.memory,
                                            job->response.size, search_url);
    free(search_url);
    if (!next_url) {
      job->status = SCRAPE_STATUS_BLOCKED;
      return -1;
    }
  }

  int verifying = !job->startpage_verifying;
  CURLcode code = next_url ? curl_easy_setopt(job->handle, CURLOPT_URL, next_url)
                           : CURLE_OUT_OF_MEMORY;
  free(next_url);
  if (code == CURLE_OK)
    code = curl_easy_setopt(job->handle, CURLOPT_FOLLOWLOCATION,
                            verifying ? 0L : 1L);
  if (code != CURLE_OK) {
    job->status = SCRAPE_STATUS_FETCH_ERROR;
    return -1;
  }
  job->startpage_verifying = verifying;
  if (verifying)
    job->startpage_challenge_attempts++;
  job->response.size = 0;
  job->response.memory[0] = '\0';
  job->http_status = 0;
  job->status = SCRAPE_STATUS_PENDING;
  return 1;
}

static int process_response(ScrapeJob *job, CURL *handle, CURLcode result) {
  curl_easy_getinfo(handle, CURLINFO_RESPONSE_CODE, &job->http_status);

  if (result == CURLE_OK) {
    int next = advance_startpage_request(job);
    if (next > 0)
      return 1;
    if (next == 0)
      parse_and_cache_response(job);
  } else {
    job->results_count = 0;
    job->status = SCRAPE_STATUS_FETCH_ERROR;
  }

  if (is_ddg_job(job) && job->current_page < job->page &&
      (job->status == SCRAPE_STATUS_OK || job->status == SCRAPE_STATUS_EMPTY)) {
    char *data = build_ddg_next_page_data(job->response.memory,
                                         job->response.size);
    cleanup_job_results(job);
    if (data) {
      int ready = configure_ddg_post(job, data) == 0;
      free(data);
      if (ready) {
        job->current_page++;
        job->response.size = 0;
        job->response.memory[0] = '\0';
        job->http_status = 0;
        job->status = SCRAPE_STATUS_PENDING;
        return 1;
      }
      job->status = SCRAPE_STATUS_FETCH_ERROR;
    } else {
      job->status = SCRAPE_STATUS_EMPTY;
    }
  }

  cleanup_job_handle(job, handle);
  return 0;
}

int setup_job(ScrapeJob *job, CURLM *multi_handle) {
  cleanup_job_handle(job, job->handle);
  if (job->handle)
    curl_easy_cleanup(job->handle);
  job->handle = NULL;

  cleanup_job_results(job);
  job->http_status = 0;
  job->status = SCRAPE_STATUS_PENDING;
  job->current_page = job->page;
  job->startpage_challenge_attempts = 0;
  job->startpage_verifying = 0;

  if (check_cache_for_job(job))
    return 0;

  cleanup_job_results(job);

  char *encoded_query = curl_easy_escape(NULL, job->query, 0);
  if (!encoded_query) {
    job->status = SCRAPE_STATUS_FETCH_ERROR;
    return -1;
  }

  char *read = encoded_query;
  char *write = encoded_query;
  while (*read) {
    if (read[0] == '%' && read[1] == '2' && read[2] == '0') {
      *write++ = '+';
      read += 3;
    } else {
      *write++ = *read++;
    }
  }
  *write = '\0';

  char *full_url =
      build_search_url(job->engine->base_url,
                       is_ddg_job(job) ? NULL : job->engine->page_param,
                       job->engine->page_multiplier, job->engine->page_base,
                       encoded_query, job->page);
  int ready = full_url && configure_job_request(job, full_url) == 0;

  free(full_url);
  curl_free(encoded_query);
  if (ready && curl_multi_add_handle(multi_handle, job->handle) == CURLM_OK)
    return 0;

  cleanup_job_handle(job, job->handle);
  if (job->handle)
    curl_easy_cleanup(job->handle);
  job->handle = NULL;
  job->status = SCRAPE_STATUS_FETCH_ERROR;
  return -1;
}

static void cleanup_unfinished_jobs(CURLM *multi_handle, ScrapeJob *jobs,
                                    int num_jobs) {
  for (int i = 0; i < num_jobs; i++) {
    if (!jobs[i].handle)
      continue;

    curl_multi_remove_handle(multi_handle, jobs[i].handle);
    cleanup_job_handle(&jobs[i], jobs[i].handle);
    curl_easy_cleanup(jobs[i].handle);
    jobs[i].handle = NULL;

    if (jobs[i].status == SCRAPE_STATUS_PENDING)
      jobs[i].status = SCRAPE_STATUS_FETCH_ERROR;
  }
}

int handle_responses(CURLM *multi_handle, ScrapeJob *jobs, int num_jobs) {
  CURLMsg *msg;
  int msgs_left;

  while ((msg = curl_multi_info_read(multi_handle, &msgs_left))) {
    if (msg->msg != CURLMSG_DONE)
      continue;

    CURL *handle = msg->easy_handle;

    for (int i = 0; i < num_jobs; i++) {
      if (jobs[i].handle && jobs[i].handle == handle) {
        CURLcode result = msg->data.result;
        curl_multi_remove_handle(multi_handle, handle);
        if (process_response(&jobs[i], handle, result)) {
          if (curl_multi_add_handle(multi_handle, handle) == CURLM_OK)
            break;
          jobs[i].status = SCRAPE_STATUS_FETCH_ERROR;
          cleanup_job_handle(&jobs[i], handle);
        }
        curl_easy_cleanup(handle);
        jobs[i].handle = NULL;
        break;
      }
    }
  }

  return 0;
}

int should_retry(ScrapeJob *jobs, int num_jobs) {
  if (proxy_count <= 0)
    return 0;

  for (int i = 0; i < num_jobs; i++) {
    if (jobs[i].status == SCRAPE_STATUS_FETCH_ERROR ||
        jobs[i].status == SCRAPE_STATUS_BLOCKED)
      return 1;
  }
  return 0;
}

int scrape_engines_parallel(ScrapeJob *jobs, int num_jobs) {
  int retries = 0;

retry:;
  CURLM *multi_handle = curl_multi_init();
  if (!multi_handle)
    return -1;

  for (int i = 0; i < num_jobs; i++) {
    setup_job(&jobs[i], multi_handle);
  }

  http_delay();

  while (1) {
    int still_running = 0;
    CURLMcode mc = curl_multi_perform(multi_handle, &still_running);
    handle_responses(multi_handle, jobs, num_jobs);
    if (mc != CURLM_OK)
      break;

    int active = 0;
    for (int i = 0; i < num_jobs; i++)
      active += jobs[i].handle != NULL;
    if (!active)
      break;

    int numfds = 0;
    mc = curl_multi_wait(multi_handle, NULL, 0, 1000, &numfds);
    if (mc != CURLM_OK)
      break;
  }

  cleanup_unfinished_jobs(multi_handle, jobs, num_jobs);
  curl_multi_cleanup(multi_handle);

  if (retries < max_proxy_retries && should_retry(jobs, num_jobs)) {
    retries++;
    goto retry;
  }

  return 0;
}

int scrape_engine(const SearchEngine *engine, const char *query,
                  SearchResult **out_results, int max_results) {
  ScrapeJob job = {.engine = engine,
                   .query = (char *)query,
                   .out_results = out_results,
                   .max_results = max_results,
                   .results_count = 0,
                   .page = 1,
                   .http_status = 0,
                   .status = SCRAPE_STATUS_PENDING};

  scrape_engines_parallel(&job, 1);
  return job.results_count;
}
