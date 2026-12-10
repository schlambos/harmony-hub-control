// SPDX-License-Identifier: GPL-2.0
/*
 * Host test of the night mode truth table (issue #279). The policy is the same header the
 * kernel driver includes, so this is the table the hub runs.
 *
 *   cc -Wall -Wextra -Werror -I../drivers -o /tmp/pimento_policy_test pimento_policy_test.c
 *   /tmp/pimento_policy_test
 */
#include <stdio.h>

#include "harmony_pimento_policy.h"

static int failures;

static void check(int ok, const char *what, int a, int b)
{
	if (!ok) {
		printf("FAIL %s (%d, %d)\n", what, a, b);
		failures++;
	}
}

int main(void)
{
	/* what night mode shows for each value hal can write: the red errors (1, 10), the pairing
	 * blink (3) and factory mode (15); everything else, Unknown values included, is dark */
	static const int shown[16] = { 0, 1, 0, 3, 0, 0, 0, 0, 0, 0, 10, 0, 0, 0, 0, 15 };
	int v, night, find;

	for (v = 0; v <= PIMENTO_LED_MAX; v++) {
		/* normal mode never changes hal's value */
		check(pimento_shown_value(v, 0, 0, 0) == v, "normal mode is the identity", v, 0);
		/* night mode follows the table */
		check(pimento_shown_value(v, 1, 0, 0) == shown[v], "night mode table", v,
		      pimento_shown_value(v, 1, 0, 0));
		check(pimento_night_filter(v) == shown[v], "filter table", v, pimento_night_filter(v));
		/* turning night mode off restores the last hal value */
		check(pimento_shown_value(v, 0, 0, 0) == v, "restore on off", v, 0);
		/* the Find my hub override wins in both modes, whatever hal wrote */
		for (night = 0; night <= 1; night++)
			for (find = 1; find <= PIMENTO_LED_MAX; find++)
				check(pimento_shown_value(v, night, 1, find) == find,
				      "find overrides night mode", v, find);
	}
	/* out of range is dark under the filter (the driver rejects it before it gets here) */
	check(pimento_night_filter(-1) == 0, "filter below range", -1, 0);
	check(pimento_night_filter(16) == 0, "filter above range", 16, 0);
	/* the shown set is exactly the four values in the table */
	check(PIMENTO_NIGHT_SHOW == ((1u << 1) | (1u << 3) | (1u << 10) | (1u << 15)),
	      "shown set", 0, 0);
	/* the red error states are never filtered */
	check(pimento_shown_value(1, 1, 0, 0) == 1, "red solid always shown", 1, 0);
	check(pimento_shown_value(10, 1, 0, 0) == 10, "factory data error always shown", 10, 0);
	/* the green idle state and both IR flashes are dark */
	check(pimento_shown_value(4, 1, 0, 0) == 0, "green idle off", 4, 0);
	check(pimento_shown_value(6, 1, 0, 0) == 0, "green IR flash off", 6, 0);
	check(pimento_shown_value(9, 1, 0, 0) == 0, "red IR flash off", 9, 0);

	if (failures) {
		printf("%d failure(s)\n", failures);
		return 1;
	}
	printf("ok: night mode truth table (16 values x normal/night/find)\n");
	return 0;
}
