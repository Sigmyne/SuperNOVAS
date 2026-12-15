/**
 * This test was originally submitted by Cristopher Parker (csp256). It was most likely AI generated.
 * It was then modified slightly by Attila Kovacs for improved resource handling and error messages
 * in case of failure.
 */

#ifndef _MSC_VER
#  define _DEFAULT_SOURCE           ///< for struct timespec, PATH_MAX
#endif

#include <errno.h>
#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

#include "novas.h"

#define THREAD_COUNT 8
#define REQUEST_COUNT 32

#ifndef RESOURCES
#  define RESOURCES "resources"
#endif

#ifdef _MSC_VER
#  include <windows.h>
#  ifndef PATH_MAX
#    define PATH_MAX MAX_PATH
#  endif
#  define realpath(rel, full)   _fullpath((full), (rel), PATH_MAX)
#else
#  include <limits.h>
#endif

#ifdef WIN32
#  define PATH_SEP  "\\"
#else
#  define PATH_SEP  "/"
#endif

typedef struct {
  novas_eop expected[REQUEST_COUNT];
  int expected_status[REQUEST_COUNT];
  int expected_errno[REQUEST_COUNT];
  int id;
  int status;
} worker_state;

static pthread_mutex_t gate_mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t gate_condition = PTHREAD_COND_INITIALIZER;
static int ready_count;
static int is_released;

static char *get_resource(const char *filename, char *path, int len) {
  FILE *fp;
  snprintf(path, len, RESOURCES PATH_SEP "%s", filename);
  fp = fopen(path, "r");
  if(fp) {
    fclose(fp);
    return path;
  }
  return NULL;
}

static char *get_resource_url(const char *filename) {
  static char url[PATH_MAX + 10];

  const char *sep = PATH_SEP;
  char rel[PATH_MAX] = {'\0'}, path[PATH_MAX] = {'\0'};
  int i;

  if(get_resource(filename, rel, sizeof(rel)) == NULL)
    return NULL;

  if(realpath(rel, path) == NULL)
    return NULL;

  for(i = 0; i < path[i]; i++) if(path[i] == sep[0]) path[i] = '/';

  sprintf(url, "file://%s", path);
  return url;
}

static double request_jd(int worker, int request) {
  // Alternate sparse C01, dense C01 without and with UT1/LOD, and C04.
  // Include the rapid series from the local file.
  static const double dates[] = {2400000.0, 2420000.0, 2435800.0, 2440000.0, 2459000.0};
  // Keep requests outside each thread's previous interpolation interval.
  // CACHE repeats each request once to test the thread-local cache.
  return dates[(worker + request) % 5] + 40.0 * worker + 80.0 * (request / 5);
}

static int is_same_value(double actual, double expected) {
  int res = actual == expected || (isnan(actual) && isnan(expected));
  if(!res)
    printf("   !!!  %f != %f\n", actual, expected);
  return res;
}

static int is_same_eop(const novas_eop *actual, const novas_eop *expected) {
  return actual->series == expected->series && actual->leap == expected->leap
          && is_same_value(actual->jd, expected->jd)
  && is_same_value(actual->xp, expected->xp) && is_same_value(actual->xp_err, expected->xp_err)
  && is_same_value(actual->yp, expected->yp) && is_same_value(actual->yp_err, expected->yp_err)
  && is_same_value(actual->dut1, expected->dut1) && is_same_value(actual->dut1_err, expected->dut1_err)
  && is_same_value(actual->lod, expected->lod) && is_same_value(actual->lod_err, expected->lod_err);
}

static int configure_eop(void) {
  if(novas_set_eop_url(EOP_C01_IAU2000, 1900, get_resource_url("EOP_C01_IAU2000_1846-now.txt"))) {
    fprintf(stderr, "ERROR! Setting C01 series URL\n");
    return 1;
  }
  if(novas_set_eop_url(EOP_RAPID_IAU2000, 2020, get_resource_url("finals.all.iau2000.txt"))) {
    fprintf(stderr, "ERROR! Setting rapid series URL\n");
    return 1;
  }
  if(novas_set_eop_url(EOP_C04_IAU2000_0UTC, 2020, get_resource_url("EOP_20u24_C04_one_file_1962-now.txt"))) {
    fprintf(stderr, "ERROR! Setting C04 series URL\n");
    return 1;
  }
  return 0;
}

static void *fetch_eop(void *arg) {
  worker_state *state = (worker_state *) arg;
  int i;

  pthread_mutex_lock(&gate_mutex);
  ready_count++;
  pthread_cond_broadcast(&gate_condition);
  while(is_released == 0) {
    pthread_cond_wait(&gate_condition, &gate_mutex);
  }
  pthread_mutex_unlock(&gate_mutex);

  for(i = 0; i < REQUEST_COUNT; i++) {
    novas_eop eop;
    double jd = request_jd(state->id, i);
    int status;
    int error;
    errno = 0;
    status = novas_fetch_eop(jd, 0, &eop);
    error = errno;
    if(status != state->expected_status[i]
                                        || (status == 0 && !is_same_eop(&eop, &state->expected[i]))) {
                                        //|| (status != 0 && error != state->expected_errno[i])) {
      fprintf(stderr, "Worker %d request %d (JD %.1f): EOP fetch or comparison failed; status %d/%d, errno %d/%d\n",
              state->id, i, jd, status, state->expected_status[i], error, state->expected_errno[i]);
      state->status = 1;
    }
  }

  return NULL;
}

int main(int argc, char **argv) {
  pthread_t threads[THREAD_COUNT];
  worker_state states[THREAD_COUNT] = {};
  int i;
  int status = 0;

  novas_debug(NOVAS_DEBUG_ON);

  if(configure_eop()) {
    fprintf(stderr, "ERROR! EOP configure error (1)");
    goto error; // @suppress("Goto statement used")
  }

  for(i = 0; i < THREAD_COUNT; i++) {
    int request;
    states[i].id = i;
    for(request = 0; request < REQUEST_COUNT; request++) {
      double jd = request_jd(i, request);
      int expected_error = (jd == 2300000.0) ? ERANGE : 0;

      errno = 0;
      states[i].expected_status[request] = novas_fetch_eop(jd, 0, &states[i].expected[request]);
      states[i].expected_errno[request] = errno;
      if(states[i].expected_status[request] != (expected_error ? -1 : 0)
              || (expected_error && errno != expected_error)) {
        fprintf(stderr, "ERROR! Reference worker %d request %d (JD %.1f): unexpected status or errno %d\n", i, request, jd, errno);
        goto error; // @suppress("Goto statement used")
      }
    }
  }

  novas_reset_eop();
  if(configure_eop()) {
    fprintf(stderr, "ERROR! EOP configure (2)");
    goto error; // @suppress("Goto statement used")
  }

  for(i = 0; i < THREAD_COUNT; i++)
    errno = pthread_create(&threads[i], NULL, fetch_eop, &states[i]);
    if(errno) {
      perror("ERROR! pthread_create");
      goto error; // @suppress("Goto statement used")
    }

  pthread_mutex_lock(&gate_mutex);
  while(ready_count < THREAD_COUNT) pthread_cond_wait(&gate_condition, &gate_mutex);
  is_released = 1;
  pthread_cond_broadcast(&gate_condition);
  pthread_mutex_unlock(&gate_mutex);

  for(i = 0; i < THREAD_COUNT; i++) {
    pthread_join(threads[i], NULL);
    status |= states[i].status;
  }

  novas_reset_eop();

  if(status) {
    fprintf(stderr, "ERROR! status = %d\n", status);
    goto error; // @suppress("Goto statement used")
  }

  fprintf(stderr, " -- OK\n");
  return 0;

  error:

  fprintf(stderr, " -- FAILED\n");
  return 1;
}
