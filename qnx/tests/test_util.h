/* Minimal test helpers shared by the host unit tests. */
#ifndef TEST_UTIL_H
#define TEST_UTIL_H

#include <stdio.h>

extern int test_failures;
extern int test_checks;

#define EXPECT(cond, ...)                                                    \
    do {                                                                     \
        test_checks++;                                                       \
        if (!(cond)) {                                                       \
            test_failures++;                                                 \
            printf("FAIL %s:%d: ", __FILE__, __LINE__);                      \
            printf(__VA_ARGS__);                                             \
            printf("\n");                                                    \
        }                                                                    \
    } while (0)

#define EXPECT_VERDICT(got, want) \
    EXPECT((got) == (want), "got %s, want %s", interlock_verdict_name(got), interlock_verdict_name(want))

#define EXPECT_NEAR(got, want, tol, what) \
    EXPECT(fabs((double)(got) - (double)(want)) <= (tol), "%s: got %.6f, want %.6f", what, (double)(got), (double)(want))

static inline int test_report(void)
{
    printf("%d/%d checks passed\n", test_checks - test_failures, test_checks);
    return test_failures ? 1 : 0;
}

#endif
