#include "interlock_freshness.h"

#include <string.h>

void interlock_fresh_init(interlock_fresh_t *f)
{
    memset(f, 0, sizeof(*f));
}

static int64_t sample_of(uint64_t local_now_us, uint64_t sent_us)
{
    /* Unsigned subtraction then reinterpret: well-defined for any two clocks. */
    return (int64_t)(local_now_us - sent_us);
}

int64_t interlock_fresh_excess(interlock_fresh_t *f, uint64_t now, uint64_t sent_us)
{
    const int64_t y_new = sample_of(now, sent_us);

    /* Collect recent samples as (x = seconds before now, y = sample relative to y_new).
     * Working relative to the newest values keeps the doubles small and exact. */
    double xs[INTERLOCK_FRESH_WINDOW], ys[INTERLOCK_FRESH_WINDOW];
    unsigned n = 0;
    double xmin = 0.0;
    for (unsigned i = 0; i < f->count; i++) {
        const uint64_t age = now - f->local_us[i];
        if (f->local_us[i] > now || age > INTERLOCK_FRESH_SPAN_US) {
            continue;   /* expired (or from the future after a restart) */
        }
        xs[n] = -(double)age / 1e6;
        ys[n] = (double)(f->sample_us[i] - y_new);
        if (xs[n] < xmin) xmin = xs[n];
        n++;
    }
    if (n == 0) {
        f->last_drift = 0.0;
        return 0;       /* nothing recent to compare with */
    }

    /* Least-squares slope (us per s) of the on-time samples: the clock drift. */
    double b = 0.0;
    if (n >= 3 && -xmin * 1e6 >= (double)INTERLOCK_FRESH_MIN_FIT_SPAN_US) {
        double mx = 0.0, my = 0.0;
        for (unsigned i = 0; i < n; i++) { mx += xs[i]; my += ys[i]; }
        mx /= n; my /= n;
        double sxx = 0.0, sxy = 0.0;
        for (unsigned i = 0; i < n; i++) {
            sxx += (xs[i] - mx) * (xs[i] - mx);
            sxy += (xs[i] - mx) * (ys[i] - my);
        }
        if (sxx > 0.0) b = sxy / sxx;
        const double clamp = INTERLOCK_FRESH_MAX_DRIFT * 1e6;
        if (b >  clamp) b =  clamp;
        if (b < -clamp) b = -clamp;
    }
    f->last_drift = b / 1e6;

    /* Residuals against the drift line; the new message sits at x = 0, y = 0. */
    double min_res = 0.0;
    for (unsigned i = 0; i < n; i++) {
        const double r = ys[i] - b * xs[i];
        if (r < min_res) min_res = r;
    }
    const double excess = 0.0 - min_res;
    return excess > 0.0 ? (int64_t)(excess + 0.5) : 0;
}

void interlock_fresh_record(interlock_fresh_t *f, uint64_t now, uint64_t sent_us)
{
    f->local_us[f->next]  = now;
    f->sample_us[f->next] = sample_of(now, sent_us);
    f->next = (f->next + 1u) % INTERLOCK_FRESH_WINDOW;
    if (f->count < INTERLOCK_FRESH_WINDOW) {
        f->count++;
    }
}
