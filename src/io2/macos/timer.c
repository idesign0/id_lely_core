/**@file
 * This file is part of the I/O library; it contains the system timer
 * implementation for macOS.
 *
 * Darwin provides no POSIX timers -- timer_create(), timer_settime() and
 * timer_delete() are declared nowhere in the SDK -- so src/io2/posix/timer.c
 * cannot be built there. Rather than reimplement the timer state machine on
 * kqueue's EVFILT_TIMER, this file reuses the user-defined timer from
 * src/io2/user/timer.c, which already owns all of it: periodic rearming,
 * overrun counting, wait submission and cancellation. What is added here is the
 * one piece a user-defined timer lacks, namely something to advance its clock.
 *
 * A helper thread sleeps until the expiry the timer reports through its setnext
 * callback, reads the real clock, and hands the value to the timer's own clock
 * with io_clock_settime(), which fires whatever has come due. Waits are
 * therefore executed on the executor exactly as they are everywhere else; only
 * the sleeping is platform-specific.
 *
 * @copyright 2016-2020 Lely Industries N.V.
 *
 * @par Licence
 * Licensed under the Apache License, Version 2.0 (the "License"); you may not
 * use this file except in compliance with the License. You may obtain a copy of
 * the License at
 *
 *     http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS, WITHOUT
 * WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied. See the
 * License for the specific language governing permissions and limitations under
 * the License.
 */

#include "io2.h"

#if !LELY_NO_STDIO && defined(__APPLE__)

#include <lely/io2/ctx.h>
#include <lely/io2/posix/poll.h>
#include <lely/io2/sys/timer.h>
#include <lely/io2/user/timer.h>
#include <lely/util/errnum.h>

#include <assert.h>
#include <errno.h>
#include <pthread.h>
#include <stdlib.h>
#include <time.h>

/// The state shared between a timer and the thread that advances its clock.
struct io_macos_timer {
	/// The user-defined timer doing the actual work.
	io_timer_t *timer;
	/// The clock the caller asked for (CLOCK_REALTIME or CLOCK_MONOTONIC).
	clockid_t clockid;
	pthread_mutex_t mtx;
	pthread_cond_t cond;
	pthread_t thr;
	/// Whether #thr is running and joinable.
	int started;
	/// Set by io_macos_timer_destroy() to stop #thr.
	int shutdown;
	/// Whether #next holds an expiry time.
	int armed;
	/// The next expiry, as reported by the timer's setnext callback.
	struct timespec next;
};

static void
io_macos_timer_setnext(const struct timespec *tp, void *arg)
{
	struct io_macos_timer *impl = arg;
	assert(impl);

	pthread_mutex_lock(&impl->mtx);
	if (tp) {
		impl->next = *tp;
		impl->armed = 1;
	} else {
		impl->armed = 0;
	}
	pthread_cond_signal(&impl->cond);
	pthread_mutex_unlock(&impl->mtx);
}

static void *
io_macos_timer_thread(void *arg)
{
	struct io_macos_timer *impl = arg;
	assert(impl);

	pthread_mutex_lock(&impl->mtx);
	while (!impl->shutdown) {
		if (!impl->armed) {
			// Nothing is due; wait for setnext() or for shutdown.
			pthread_cond_wait(&impl->cond, &impl->mtx);
			continue;
		}

		struct timespec next = impl->next;
		struct timespec now = { 0, 0 };
		clock_gettime(impl->clockid, &now);

		if (now.tv_sec < next.tv_sec
				|| (now.tv_sec == next.tv_sec
						&& now.tv_nsec < next.tv_nsec)) {
			// Sleep for the remaining interval. pthread_cond_timedwait() measures
			// absolute time against CLOCK_REALTIME, so a monotonic deadline is
			// converted by taking the difference rather than passing it straight
			// through -- the two clocks do not share an epoch.
			struct timespec delta = { next.tv_sec - now.tv_sec,
				next.tv_nsec - now.tv_nsec };
			if (delta.tv_nsec < 0) {
				delta.tv_sec--;
				delta.tv_nsec += 1000000000L;
			}
			struct timespec abs = { 0, 0 };
			clock_gettime(CLOCK_REALTIME, &abs);
			abs.tv_sec += delta.tv_sec;
			abs.tv_nsec += delta.tv_nsec;
			if (abs.tv_nsec >= 1000000000L) {
				abs.tv_sec++;
				abs.tv_nsec -= 1000000000L;
			}
			pthread_cond_timedwait(&impl->cond, &impl->mtx, &abs);
			// Re-examine from the top: the deadline may have moved or been
			// cancelled while this thread was sleeping.
			continue;
		}

		// The expiry has passed. Hand the current time to the timer's own clock,
		// which runs every wait that has come due and calls setnext() again with
		// the following expiry. The lock is dropped first: io_clock_settime()
		// takes the timer's lock and may submit tasks to the executor.
		io_clock_t *clock = io_timer_get_clock(impl->timer);
		pthread_mutex_unlock(&impl->mtx);
		io_clock_settime(clock, &now);
		pthread_mutex_lock(&impl->mtx);
	}
	pthread_mutex_unlock(&impl->mtx);

	return NULL;
}

io_timer_t *
io_timer_create(io_poll_t *poll, ev_exec_t *exec, clockid_t clockid)
{
	// The polling instance is used only for its I/O context: unlike the POSIX
	// implementation, expiries do not arrive as descriptor or signal events.
	io_ctx_t *ctx = poll ? io_poll_get_ctx(poll) : NULL;
	if (!ctx) {
		set_errnum(ERRNUM_INVAL);
		return NULL;
	}

	int errsv = errno;

	struct io_macos_timer *impl = malloc(sizeof(*impl));
	if (!impl) {
		set_errc(errno2c(errno));
		goto error_malloc;
	}
	impl->timer = NULL;
	impl->clockid = clockid;
	impl->started = 0;
	impl->shutdown = 0;
	impl->armed = 0;
	impl->next = (struct timespec){ 0, 0 };

	if (pthread_mutex_init(&impl->mtx, NULL)) {
		set_errc(errno2c(errno));
		goto error_mtx;
	}
	if (pthread_cond_init(&impl->cond, NULL)) {
		set_errc(errno2c(errno));
		goto error_cond;
	}

	impl->timer = io_user_timer_create(
			ctx, exec, &io_macos_timer_setnext, impl);
	if (!impl->timer)
		goto error_timer;

	if (pthread_create(&impl->thr, NULL, &io_macos_timer_thread, impl)) {
		set_errc(errno2c(errno));
		goto error_thread;
	}
	impl->started = 1;

	errno = errsv;
	return impl->timer;

error_thread:
	io_user_timer_destroy(impl->timer);
error_timer:
	pthread_cond_destroy(&impl->cond);
error_cond:
	pthread_mutex_destroy(&impl->mtx);
error_mtx:
	free(impl);
error_malloc:
	errno = errsv;
	return NULL;
}

void
io_timer_destroy(io_timer_t *timer)
{
	if (!timer)
		return;

	// The setnext argument is the only route back from the timer to this state,
	// so it is read before the timer is destroyed.
	struct io_macos_timer *impl = io_user_timer_get_arg(timer);

	if (impl) {
		pthread_mutex_lock(&impl->mtx);
		impl->shutdown = 1;
		pthread_cond_signal(&impl->cond);
		pthread_mutex_unlock(&impl->mtx);
		if (impl->started)
			pthread_join(impl->thr, NULL);
	}

	io_user_timer_destroy(timer);

	if (impl) {
		pthread_cond_destroy(&impl->cond);
		pthread_mutex_destroy(&impl->mtx);
		free(impl);
	}
}

#endif // !LELY_NO_STDIO && __APPLE__
