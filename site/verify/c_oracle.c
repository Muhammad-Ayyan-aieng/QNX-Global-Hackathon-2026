/*
 * c_oracle.c - runs the REAL check_move() from qnx/src/interlock_rules.c on proposals read from
 * stdin, so site/verify/compare.js can prove the browser port (site/rules.js) gives the same answers.
 *
 *   gcc -O2 -I../../qnx/include c_oracle.c ../../qnx/src/interlock_crc32.c \
 *       ../../qnx/src/interlock_freshness.c -lm -o c_oracle
 *
 * Input lines:  px py pz tx ty tz duration_ms person x0 y0 x1 y1
 * Output lines: VERDICT measured limit        (%.9g)
 */
#include "../../qnx/src/interlock_rules.c"   /* same translation unit: check_move is static */
#include <stdio.h>

int main(void)
{
    interlock_limits_t lim;
    interlock_default_limits(&lim);
    const float home[3] = { 0.0f, 0.0f, 0.3f };
    interlock_state_t st;
    interlock_state_init(&st, home);

    float p[3], t[3], b[4];
    unsigned dur;
    int person;
    while (scanf("%f %f %f %f %f %f %u %d %f %f %f %f", &p[0], &p[1], &p[2], &t[0], &t[1], &t[2],
                 &dur, &person, &b[0], &b[1], &b[2], &b[3]) == 12) {
        memcpy(st.position_m, p, sizeof(p));
        st.person_present = person;
        const interlock_box_t box = { { b[0], b[1], 0.0f }, { b[2], b[3], 0.0f } };
        st.person = box;
        interlock_cmd_wire_t cmd;
        memset(&cmd, 0, sizeof(cmd));
        cmd.duration_ms = dur;
        const interlock_decision_t d = check_move(&lim, &st, &cmd, t);
        printf("%s %.9g %.9g\n", interlock_verdict_name(d.verdict), d.measured, d.limit);
    }
    return 0;
}
