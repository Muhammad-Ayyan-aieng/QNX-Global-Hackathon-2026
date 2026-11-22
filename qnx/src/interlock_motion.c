#include "interlock_motion.h"

#include <math.h>
#include <string.h>

void interlock_motion_init(interlock_motion_t *m, const float home[3], float max_decel)
{
    memset(m, 0, sizeof(*m));
    memcpy(m->pos, home, sizeof(m->pos));
    memcpy(m->start, home, sizeof(m->start));   /* "current segment" = home -> home */
    m->max_decel = max_decel;
}

int interlock_motion_start(interlock_motion_t *m, const float target[3], float duration_s)
{
    if (m->moving || duration_s <= 0.0f) {
        return -1;
    }

    float d2 = 0.0f;
    float delta[3];
    for (int i = 0; i < 3; i++) {
        delta[i] = target[i] - m->pos[i];
        d2 += delta[i] * delta[i];
    }
    const float d = sqrtf(d2);

    memcpy(m->start, m->pos, sizeof(m->start));
    m->dist     = d;
    m->duration = duration_s;
    m->elapsed  = 0.0f;
    m->s        = 0.0f;
    m->speed    = 0.0f;
    m->braking  = 0;
    for (int i = 0; i < 3; i++) {
        m->dir[i] = (d > 0.0f) ? delta[i] / d : 0.0f;
    }
    m->moving = 1;
    return 0;
}

static void place(interlock_motion_t *m)
{
    if (m->s > m->dist) {
        m->s = m->dist;
    }
    for (int i = 0; i < 3; i++) {
        m->pos[i] = m->start[i] + m->dir[i] * m->s;
    }
}

void interlock_motion_step(interlock_motion_t *m, float dt)
{
    if (!m->moving || dt <= 0.0f) {
        return;
    }

    if (m->braking) {
        const float v0 = m->speed;
        float v1 = v0 - m->max_decel * dt;
        if (v1 < 0.0f) {
            v1 = 0.0f;
        }
        m->s += 0.5f * (v0 + v1) * dt;   /* exact for constant deceleration */
        m->speed = v1;
        place(m);
        if (m->speed <= 0.0f || m->s >= m->dist) {
            m->speed   = 0.0f;
            m->moving  = 0;
            m->braking = 0;
        }
        return;
    }

    m->elapsed += dt;
    const float T = m->duration;
    if (m->elapsed >= T) {
        m->s      = m->dist;
        m->speed  = 0.0f;
        m->moving = 0;
        place(m);
        return;
    }

    const float a = 4.0f * m->dist / (T * T);  /* profile acceleration */
    if (m->elapsed <= 0.5f * T) {
        m->s     = 0.5f * a * m->elapsed * m->elapsed;
        m->speed = a * m->elapsed;
    } else {
        const float tr = T - m->elapsed;
        m->s     = m->dist - 0.5f * a * tr * tr;
        m->speed = a * tr;
    }
    place(m);
}

void interlock_motion_brake(interlock_motion_t *m)
{
    if (m->moving) {
        m->braking = 1;
    }
}
