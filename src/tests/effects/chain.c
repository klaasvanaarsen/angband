/*
 * effects/chain
 * Test handling of effect chains and the container (RANDOM and SELECT) or
 * logic operation effects (BREAK, SKIP, BREAK_IF, and SKIP_IF) that are used
 * in chains.
 */

#include "unit-test.h"
#include "test-utils.h"
#include "cave.h"
#include "effects.h"
#include "effects-info.h"
#include "game-world.h"
#include "generate.h"
#include "init.h"
#include "mon-make.h"
#include "player.h"
#include "player-birth.h"
#include "player-calcs.h"
#include "player-timed.h"
#include "player-util.h"
#include "save-charoutput.h"
#include "source.h"
#include "z-dice.h"

struct simple_effect {
	int t_index, radius, other;
	const char *st_str;
	const char *d_str;
};

int setup_tests(void **state) {
	set_file_paths();
	init_angband();
#ifdef UNIX
	/* Necessary for creating the randart file. */
	create_needed_dirs();
#endif
	/* Set up the player so there's a target available for the effects. */
	if (!player_make_simple(NULL, NULL, "Tester")) {
		cleanup_angband();
		return 1;
	}
	prepare_next_level(player);
	on_new_level();
	return 0;
}

int teardown_tests(void *state) {
	wipe_mon_list(cave, player);
	cleanup_angband();
	return 0;
}

static void restore_to_full_health(void)
{
	player->chp = player->mhp;
	if (player->upkeep) player->upkeep->redraw |= (PR_HP);
}

static struct effect *build_effect_chain(const struct simple_effect *earr,
	int count)
{
	struct effect *prev = NULL;
	int i = count;

	/* Work backwards to make building the linked list easier. */
	while (i > 0) {
		struct effect *curr = mem_zalloc(sizeof(*curr));

		--i;
		curr->next = prev;
		curr->index = earr[i].t_index;
		if (earr[i].d_str) {
			curr->dice = dice_new();
			if (!dice_parse_string(curr->dice, earr[i].d_str)) {
				free_effect(curr);
				return NULL;
			}
		}
		curr->subtype = effect_subtype(curr->index, earr[i].st_str);
		if (curr->subtype == -1) {
			free_effect(curr);
			return NULL;
		}
		curr->radius = earr[i].radius;
		curr->other = earr[i].other;
		prev = curr;
	}
	return prev;
}

static int test_chain1_execute(void *state) {
	struct simple_effect ea[] = {
		{ EF_DAMAGE, 0, 0, "NONE", "1" },
	};
	struct effect *ec = build_effect_chain(ea, (int)N_ELEMENTS(ea));
	bool completed = false, ident = true;

	if (ec) {
		restore_to_full_health();
		completed = effect_do(ec, source_player(), NULL, &ident, true,
			0, 0, false, NULL);
		free_effect(ec);
	}
	notnull(ec);
	require(completed);
	require(ident);
	eq(player->chp, player->mhp - 1);
	ok;
}

static int test_chain2_execute(void *state) {
	struct simple_effect ea[] = {
		{ EF_DAMAGE, 0, 0, "NONE", "2" },
		{ EF_HEAL_HP, 0, 0, "NONE", "1" },
	};
	struct effect *ec = build_effect_chain(ea, (int)N_ELEMENTS(ea));
	bool completed = false, ident = true;

	if (ec) {
		restore_to_full_health();
		completed = effect_do(ec, source_player(), NULL, &ident, true,
			0, 0, false, NULL);
		free_effect(ec);
	}
	notnull(ec);
	require(completed);
	require(ident);
	eq(player->chp, player->mhp - 1);
	ok;
}

static int test_chain3_execute(void *state) {
	struct simple_effect ea[] = {
		{ EF_DAMAGE, 0, 0, "NONE", "5" },
		{ EF_HEAL_HP, 0, 0, "NONE", "4" },
		{ EF_DAMAGE, 0, 0, "NONE", "2" },
	};
	struct effect *ec = build_effect_chain(ea, (int)N_ELEMENTS(ea));
	bool completed = false, ident = true;

	if (ec) {
		restore_to_full_health();
		completed = effect_do(ec, source_player(), NULL, &ident, true,
			0, 0, false, NULL);
		free_effect(ec);
	}
	notnull(ec);
	require(completed);
	require(ident);
	eq(player->chp, player->mhp - 3);
	ok;
}

/*
 * A RANDOM effect with a negative number of subeffects should do nothing
 * successfully.
 */
static int test_randomneg_execute(void *state) {
	struct simple_effect ea[] = {
		{ EF_RANDOM, 0, 0, "NONE", "-4+1d2" },
	};
	struct effect *ec = build_effect_chain(ea, (int)N_ELEMENTS(ea));
	bool completed = false, ident = true;

	if (ec) {
		completed = effect_do(ec, source_player(), NULL, &ident, true,
			0, 0, false, NULL);
		free_effect(ec);
	}
	notnull(ec);
	require(completed);
	require(ident);
	ok;
}

/* A RANDOM effect with zero subeffects should do nothing successfully.  */
static int test_random0_execute(void *state) {
	struct simple_effect ea[] = {
		{ EF_RANDOM, 0, 0, "NONE", "0" },
	};
	struct effect *ec = build_effect_chain(ea, (int)N_ELEMENTS(ea));
	bool completed = false, ident = true;

	if (ec) {
		completed = effect_do(ec, source_player(), NULL, &ident, true,
			0, 0, false, NULL);
		free_effect(ec);
	}
	notnull(ec);
	require(completed);
	require(ident);
	ok;
}

static int test_random1_execute(void *state) {
	struct simple_effect ea[] = {
		{ EF_RANDOM, 0, 0, "NONE", "1" },
		{ EF_DAMAGE, 0, 0, "NONE", "1" },
	};
	struct effect *ec = build_effect_chain(ea, (int)N_ELEMENTS(ea));
	bool completed = false, ident = true;

	if (ec) {
		restore_to_full_health();
		completed = effect_do(ec, source_player(), NULL, &ident, true,
			0, 0, false, NULL);
		free_effect(ec);
	}
	notnull(ec);
	require(completed);
	require(ident);
	eq(player->chp, player->mhp - 1);
	ok;
}

static int test_random2_execute(void *state) {
	struct simple_effect ea[] = {
		{ EF_RANDOM, 0, 0, "NONE", "2" },
		{ EF_DAMAGE, 0, 0, "NONE", "1" },
		{ EF_TIMED_INC, 0, 0, "BOLD", "10" },
	};
	struct effect *ec = build_effect_chain(ea, (int)N_ELEMENTS(ea));
	bool completed = false, ident = true;

	if (ec) {
		restore_to_full_health();
		player_clear_timed(player, TMD_BOLD, false, false);
		completed = effect_do(ec, source_player(), NULL, &ident, true,
			0, 0, false, NULL);
		free_effect(ec);
	}
	notnull(ec);
	require(completed);
	require(ident);
	require((player->chp == player->mhp - 1 || player->timed[TMD_BOLD]) &&
		!(player->chp == player->mhp - 1 && player->timed[TMD_BOLD]));
	ok;
}

/*
 * Check that a RANDOM effect which says it has more subeffects than it does
 * is handled gracefully.
 */
static int test_randomover_execute(void *state) {
	struct simple_effect ea[] = {
		{ EF_RANDOM, 0, 0, "NONE", "10" },
	};
	struct effect *ec = build_effect_chain(ea, (int)N_ELEMENTS(ea));
	bool completed = false, ident = true;

	if (ec) {
		completed = effect_do(ec, source_player(), NULL, &ident, true,
			0, 0, false, NULL);
		free_effect(ec);
	}
	notnull(ec);
	require(completed);
	require(ident);
	ok;
}

/*
 * There's a non-deterministic aspect to this test.  It could fail (about .01%
 * of the time) even if random selection is working correctly.
 */
static int test_random_stats(void *state) {
	struct simple_effect ea[] = {
		{ EF_RANDOM, 0, 0, "NONE", "2" },
		{ EF_DAMAGE, 0, 0, "NONE", "1" },
		{ EF_DAMAGE, 0, 0, "NONE", "2" },
	};
	struct effect *ec = build_effect_chain(ea, (int)N_ELEMENTS(ea));
	int nsim = 1000, i = 0;
	int bins[2] = { 0, 0 };

	if (ec) {
		while (1) {
			bool completed = false, ident = true;

			if (i >= nsim) break;
			restore_to_full_health();
			player_clear_timed(player, TMD_BOLD, false, false);
			completed = effect_do(ec, source_player(), NULL,
				&ident, true, 0, 0, false, NULL);
			if (!completed) break;
			if (player->mhp - player->chp == 1) {
				++bins[0];
			} else if (player->mhp - player->chp == 2) {
				++bins[1];
			} else {
				break;
			}
			++i;
		}
		free_effect(ec);
	}
	require(i == nsim && (bins[0] + bins[1]) == nsim);
	/*
         * By my calculation of the Chernoff upper bound for the cumulative
	 * distribution function of the binomial distribution,
	 * https://en.wikipedia.org/wiki/Binomial_distribution#Tail_bounds
	 * , with n = 1000 and p = 0.5, 432 is the closest point to where the
	 * upper bound crosses a probability of .0001.
	 */
	require(bins[0] >= 432 && bins[0] <= 568);
	ok;
}

/*
 * In the current implementation, a SELECT effect nested in another RANDOM
 * (or SELECT) effect is treated as a do-nothing effect with no subeffects.
 * This test exercises that.  If the implementation changes to allow proper
 * nesting of SELECT effects, this test will have to be changed.
 */
static int test_nested_random_execute(void *state) {
	struct simple_effect ea[] = {
		{ EF_RANDOM, 0, 0, "NONE", "3" },
		{ EF_DAMAGE, 0, 0, "NONE", "1" },
		{ EF_RANDOM, 0, 0, "NONE", "5" },
		{ EF_TIMED_INC, 0, 0, "BOLD", "10" },
	};
	struct effect *ec = build_effect_chain(ea, (int)N_ELEMENTS(ea));
	bool completed = false, ident = true;

	if (ec) {
		restore_to_full_health();
		player_clear_timed(player, TMD_BOLD, false, false);
		completed = effect_do(ec, source_player(), NULL, &ident, true,
			0, 0, false, NULL);
		free_effect(ec);
	}
	notnull(ec);
	require(completed);
	require(ident);
	require((player->chp == player->mhp - 1 || player->timed[TMD_BOLD] ||
		(player->chp == player->mhp && !player->timed[TMD_BOLD])) &&
		!(player->chp == player->mhp - 1 && player->timed[TMD_BOLD]));
	ok;
}

/*
 * A SELECT effect with a negative number of subeffects should do nothing
 * successfully.
 */
static int test_selectneg_execute(void *state) {
	struct simple_effect ea[] = {
		{ EF_SELECT, 0, 0, "NONE", "-4+1d2" },
	};
	struct effect *ec = build_effect_chain(ea, (int)N_ELEMENTS(ea));
	bool completed = false, ident = true;

	if (ec) {
		completed = effect_do(ec, source_player(), NULL, &ident, true,
			0, 0, false, NULL);
		free_effect(ec);
	}
	notnull(ec);
	require(completed);
	require(ident);
	ok;
}

/* A SELECT effect with zero subeffects should do nothing successfully.  */
static int test_select0_execute(void *state) {
	struct simple_effect ea[] = {
		{ EF_SELECT, 0, 0, "NONE", "0" },
	};
	struct effect *ec = build_effect_chain(ea, (int)N_ELEMENTS(ea));
	bool completed = false, ident = true;

	if (ec) {
		completed = effect_do(ec, source_player(), NULL, &ident, true,
			0, 0, false, NULL);
		free_effect(ec);
	}
	notnull(ec);
	require(completed);
	require(ident);
	ok;
}

/*
 * A SELECT effect with only one choice should not prompt so this test should
 * run without special steps to avoid the prompt.
 */
static int test_select1_execute(void *state) {
	struct simple_effect ea[] = {
		{ EF_SELECT, 0, 0, "NONE", "1" },
		{ EF_DAMAGE, 0, 0, "NONE", "1" },
	};
	struct effect *ec = build_effect_chain(ea, (int)N_ELEMENTS(ea));
	bool completed = false, ident = true;

	if (ec) {
		restore_to_full_health();
		completed = effect_do(ec, source_player(), NULL, &ident, true,
			0, 0, false, NULL);
		free_effect(ec);
	}
	notnull(ec);
	require(completed);
	require(ident);
	eq(player->chp, player->mhp - 1);
	ok;
}

/*
 * A SELECT with more than one subeffect will prompt so provide a command object
 * with a preselected choice to bypass the prompt.
 */
static int test_select2_execute(void *state) {
	struct simple_effect ea[] = {
		{ EF_SELECT, 0, 0, "NONE", "2" },
		{ EF_DAMAGE, 0, 0, "NONE", "1" },
		{ EF_TIMED_INC, 0, 0, "BOLD", "10" },
	};
	struct effect *ec = build_effect_chain(ea, (int)N_ELEMENTS(ea));
	bool completed = false, ident = true;
	int choice = randint0(2);

	if (ec) {
		struct command cmd;

		restore_to_full_health();
		player_clear_timed(player, TMD_BOLD, false, false);
		memset(&cmd, 0, sizeof(cmd));
		cmd_set_arg_choice(&cmd, "list_index", choice);
		completed = effect_do(ec, source_player(), NULL, &ident, true,
			0, 0, false, &cmd);
		free_effect(ec);
	}
	notnull(ec);
	require(completed);
	require(ident);
	require(choice == 0 || choice == 1);
	if (choice == 0) {
		require(player->chp == player->mhp - 1 &&
			!player->timed[TMD_BOLD]);
	} else {
		require(player->chp == player->mhp && player->timed[TMD_BOLD]);
	}
	ok;
}

/*
 * Check that a SELECT effect which says it has more subeffects than it does
 * is handled gracefully.
 */
static int test_selectover_execute(void *state) {
	struct simple_effect ea[] = {
		{ EF_SELECT, 0, 0, "NONE", "5" },
	};
	struct effect *ec = build_effect_chain(ea, (int)N_ELEMENTS(ea));
	bool completed = false, ident = true;
	int choice = randint0(5);

	if (ec) {
		struct command cmd;

		memset(&cmd, 0, sizeof(cmd));
		cmd_set_arg_choice(&cmd, "list_index", choice);
		completed = effect_do(ec, source_player(), NULL, &ident, true,
			0, 0, false, &cmd);
		free_effect(ec);
	}
	notnull(ec);
	require(completed);
	require(ident);
	ok;
}

/*
 * In the current implementation, a SELECT effect nested in another SELECT
 * (or RANDOM) effect is treated as a do-nothing effect with no subeffects.
 * This test exercises that.  If the implementation changes to allow proper
 * nesting of SELECT effects, this test will have to be changed.
 */
static int test_nested_select_execute(void *state) {
	struct simple_effect ea[] = {
		{ EF_RANDOM, 0, 0, "NONE", "3" },
		{ EF_DAMAGE, 0, 0, "NONE", "1" },
		{ EF_SELECT, 0, 0, "NONE", "5" },
		{ EF_TIMED_INC, 0, 0, "BOLD", "10" },
	};
	struct effect *ec = build_effect_chain(ea, (int)N_ELEMENTS(ea));
	bool completed = false, ident = true;

	if (ec) {
		restore_to_full_health();
		player_clear_timed(player, TMD_BOLD, false, false);
		completed = effect_do(ec, source_player(), NULL, &ident, true,
			0, 0, false, NULL);
		free_effect(ec);
	}
	notnull(ec);
	require(completed);
	require(ident);
	require((player->chp == player->mhp - 1 || player->timed[TMD_BOLD] ||
		(player->chp == player->mhp && !player->timed[TMD_BOLD])) &&
		!(player->chp == player->mhp - 1 && player->timed[TMD_BOLD]));
	ok;
}

static int test_random_select_damages(void *state)
{
	struct simple_effect ea1[] = {
		{ EF_RANDOM, 0, 0, "NONE", "3" },
		{ EF_HEAL_HP, 0, 0, "NONE", "5" },
		{ EF_BOLT, 0, 0, "ACID", "1" },
		{ EF_TIMED_INC, 0, 0, "BOLD", "10" },
	};
	struct simple_effect ea2[] = {
		{ EF_RANDOM, 0, 0, "NONE", "3" },
		{ EF_HEAL_HP, 0, 0, "NONE", "5" },
		{ EF_TIMED_INC, 0, 0, "FAST", "8" },
		{ EF_TIMED_INC, 0, 0, "BOLD", "10" },
	};
	struct effect *ec1 = build_effect_chain(ea1, (int)N_ELEMENTS(ea1));
	struct effect *ec2 = build_effect_chain(ea2, (int)N_ELEMENTS(ea2));
	const bool expected[4] = { true, true, false, false };
	bool results[4] = { false, false, false, false };

	if (ec1) {
		results[0] = effect_damages(ec1);
		ec1->index = EF_SELECT;
		results[1] = effect_damages(ec1);
		free_effect(ec1);
	}
	if (ec2) {
		results[2] = effect_damages(ec2);
		ec2->index = EF_SELECT;
		results[3] = effect_damages(ec2);
		free_effect(ec2);
	}
	require(ec1 && ec2);
	require(results[0] == expected[0] && results[1] == expected[1] &&
		results[2] == expected[2] && results[3] == expected[3]);
	ok;
}

static int test_random_select_avg_damage(void *state)
{
	struct simple_effect ea1[] = {
		{ EF_RANDOM, 0, 0, "NONE", "3" },
		{ EF_HEAL_HP, 0, 0, "NONE", "5" },
		{ EF_BOLT, 0, 0, "ACID", "3d5" },
		{ EF_TIMED_INC, 0, 0, "BOLD", "10" },
	};
	struct simple_effect ea2[] = {
		{ EF_RANDOM, 0, 0, "NONE", "3" },
		{ EF_BOLT, 0, 0, "FIRE", "1d7" },
		{ EF_ARC, 0, 0, "COLD", "3+1d3" },
		{ EF_BOLT_OR_BEAM, 0, 0, "POIS", "6" },
	};
	struct effect *ec1 = build_effect_chain(ea1, (int)N_ELEMENTS(ea1));
	struct effect *ec2 = build_effect_chain(ea2, (int)N_ELEMENTS(ea2));
	const int expected[4] = { 3, 3, 5, 5 };
	int results[4] = { -1, -1, -1, -1 };

	if (ec1) {
		results[0] = effect_avg_damage(ec1, NULL);
		ec1->index = EF_SELECT;
		results[1] = effect_avg_damage(ec1, NULL);
		free_effect(ec1);
	}
	if (ec2) {
		results[2] = effect_avg_damage(ec2, NULL);
		ec2->index = EF_SELECT;
		results[3] = effect_avg_damage(ec2, NULL);
		free_effect(ec2);
	}
	require(results[0] == expected[0] && results[1] == expected[1] &&
		results[2] == expected[2] && results[3] == expected[3]);
	ok;
}

static int test_random_select_projection(void *state)
{
	struct simple_effect ea1[] = {
		{ EF_RANDOM, 0, 0, "NONE", "3" },
		{ EF_BALL, 3, 0, "ACID", "5" },
		{ EF_BOLT, 0, 0, "ACID", "1" },
		{ EF_ARC, 0, 0, "ACID", "10" },
	};
	struct simple_effect ea2[] = {
		{ EF_RANDOM, 0, 0, "NONE", "3" },
		{ EF_BOLT, 0, 0, "FIRE", "5" },
		{ EF_BREATH, 0, 0, "ELEC", "8" },
		{ EF_LASH, 0, 0, "POIS", "10" },
	};
	struct effect *ec1 = build_effect_chain(ea1, (int)N_ELEMENTS(ea1));
	struct effect *ec2 = build_effect_chain(ea2, (int)N_ELEMENTS(ea2));
	const char *expected[4] = { "acid", "acid", "", "" };
	bool results[4] = { false, false, false, false };
	const char* result;

	if (ec1) {
		result = effect_projection(ec1);
		results[0] = streq(result, expected[0]);
		ec1->index = EF_SELECT;
		result = effect_projection(ec1);
		results[1] = streq(result, expected[1]);
		free_effect(ec1);
	}
	if (ec2) {
		result = effect_projection(ec2);
		results[2] = streq(result, expected[2]);
		ec2->index = EF_SELECT;
		result = effect_projection(ec2);
		results[3] = streq(result, expected[3]);
		free_effect(ec2);
	}
	require(results[0] && results[1] && results[2] && results[3]);
	ok;
}

static int test_charoutput_target_damage(void *state)
{
	struct simple_effect rock_data[] = {
		{ EF_LINE, 0, 0, "KILL_WALL", "18" },
	};
	struct simple_effect fire_data[] = {
		{ EF_BOLT, 0, 0, "FIRE", "18" },
	};
	struct simple_effect light_data[] = {
		{ EF_BOLT, 0, 0, "LIGHT", "18" },
	};
	struct simple_effect weak_light_data[] = {
		{ EF_BOLT, 0, 0, "LIGHT_WEAK", "18" },
	};
	struct simple_effect nether_data[] = {
		{ EF_BOLT, 0, 0, "NETHER", "18" },
	};
	struct simple_effect drain_data[] = {
		{ EF_BOLT_STATUS_DAM, 0, 0, "MON_DRAIN", "18" },
	};
	struct simple_effect random_data[] = {
		{ EF_RANDOM, 0, 0, "NONE", "2" },
		{ EF_LINE, 0, 0, "KILL_WALL", "18" },
		{ EF_BOLT, 0, 0, "FIRE", "18" },
	};
	struct simple_effect tap_data[] = {
		{ EF_TAP_UNLIFE, 0, 0, "NONE", "18" },
	};
	struct effect *rock = build_effect_chain(rock_data, 1);
	struct effect *fire = build_effect_chain(fire_data, 1);
	struct effect *light = build_effect_chain(light_data, 1);
	struct effect *weak_light = build_effect_chain(weak_light_data, 1);
	struct effect *nether = build_effect_chain(nether_data, 1);
	struct effect *drain = build_effect_chain(drain_data, 1);
	struct effect *random = build_effect_chain(random_data, 3);
	struct effect *tap = build_effect_chain(tap_data, 1);
	struct monster_race race = { 0 };
	struct monster target = { 0 };
	double avg, min;

	target.race = &race;
	require(rock && fire && light && weak_light && nether && drain &&
		random && tap);
	require(!charoutput_effect_damage(rock, &target, 0, &avg, &min));
	eq(avg, 0); eq(min, 0);
	rf_on(race.flags, RF_HURT_ROCK);
	require(charoutput_effect_damage(rock, &target, 0, &avg, &min));
	eq(avg, 18); eq(min, 18);
	require(charoutput_effect_damage(rock, &target, 50, &avg, &min));
	eq(avg, 27); eq(min, 27);

	rf_off(race.flags, RF_HURT_ROCK);
	require(charoutput_effect_damage(random, &target, 0, &avg, &min));
	eq(avg, 9); eq(min, 0);
	rf_on(race.flags, RF_IM_FIRE);
	require(charoutput_effect_damage(fire, &target, 0, &avg, &min));
	eq(avg, 2); eq(min, 2);
	require(charoutput_effect_damage(random, &target, 0, &avg, &min));
	eq(avg, 1); eq(min, 0);
	require(charoutput_effect_damage(light, &target, 0, &avg, &min));
	eq(avg, 18); eq(min, 18);
	require(!charoutput_effect_damage(weak_light, &target, 0, &avg, &min));
	rf_on(race.flags, RF_HURT_LIGHT);
	require(charoutput_effect_damage(light, &target, 0, &avg, &min));
	eq(avg, 36); eq(min, 36);
	require(charoutput_effect_damage(weak_light, &target, 0, &avg, &min));
	eq(avg, 18); eq(min, 18);
	rf_on(race.flags, RF_UNDEAD);
	require(!charoutput_effect_damage(drain, &target, 0, &avg, &min));
	require(!charoutput_effect_damage(nether, &target, 0, &avg, &min));
	rf_off(race.flags, RF_UNDEAD);
	require(!charoutput_effect_damage(tap, &target, 0, &avg, &min));

	free_effect(tap);
	free_effect(random);
	free_effect(drain);
	free_effect(nether);
	free_effect(weak_light);
	free_effect(light);
	free_effect(fire);
	free_effect(rock);
	ok;
}

static int test_charoutput_tap_position(void *state)
{
	struct simple_effect tap_data[] = {
		{ EF_TAP_UNLIFE, 0, 0, "NONE", "18" },
	};
	struct effect *tap = build_effect_chain(tap_data, 1);
	struct monster *near, *far;
	double avg, min;

	character_dungeon = false;
	wipe_mon_list(cave, player);
	cave_free(cave);
	cave_free(player->cave);
	cave = t_build_arena(9, 9);
	player->cave = cave_new(9, 9);
	player_place(cave, player, loc(4, 4));
	character_dungeon = true;
	near = t_add_monster(cave, loc(5, 5), "skeleton kobold");
	far = t_add_monster(cave, loc(6, 4), "skeleton orc");
	mflag_on(near->mflag, MFLAG_VISIBLE);
	mflag_on(far->mflag, MFLAG_VISIBLE);

	require(tap);
	require(charoutput_effect_damage(tap, near, 0, &avg, &min));
	eq(avg, 18); eq(min, 18);
	require(charoutput_effect_damage(tap, far, 0, &avg, &min));
	eq(avg, 18); eq(min, 18);
	square_set_feat(cave, loc(5, 4), FEAT_GRANITE);
	require(!los(cave, player->grid, far->grid));
	require(charoutput_effect_damage(tap, far, 0, &avg, &min));
	eq(avg, 18); eq(min, 18);
	free_effect(tap);
	ok;
}

static int test_charoutput_conditional_spells(void *state)
{
	struct simple_effect crush_data[] = {
		{ EF_PROJECT_LOS, 0, 0, "MON_CRUSH", "18" },
		{ EF_DAMAGE, 0, 0, "NONE", "50" },
	};
	struct simple_effect random_crush_data[] = {
		{ EF_PROJECT_LOS, 0, 0, "MON_CRUSH", "1d6" },
	};
	struct simple_effect multidice_crush_data[] = {
		{ EF_PROJECT_LOS, 0, 0, "MON_CRUSH", "2d6" },
	};
	struct simple_effect drain_data[] = {
		{ EF_PROJECT_LOS_AWARE, 0, 0, "MON_DRAIN", "18" },
	};
	struct simple_effect bite_data[] = {
		{ EF_JUMP_AND_BITE, 0, 0, "NONE", "18" },
	};
	struct simple_effect random_data[] = {
		{ EF_RANDOM, 0, 0, "NONE", "2" },
		{ EF_PROJECT_LOS, 0, 0, "MON_CRUSH", "18" },
		{ EF_JUMP_AND_BITE, 0, 0, "NONE", "18" },
	};
	struct effect *crush = build_effect_chain(crush_data, 2);
	struct effect *random_crush = build_effect_chain(random_crush_data, 1);
	struct effect *multidice_crush = build_effect_chain(multidice_crush_data, 1);
	struct effect *drain = build_effect_chain(drain_data, 1);
	struct effect *bite = build_effect_chain(bite_data, 1);
	struct effect *random = build_effect_chain(random_data, 3);
	struct monster *near, *far, *undead;
	double avg, min;
	int d;

	character_dungeon = false;
	wipe_mon_list(cave, player);
	cave_free(cave);
	cave_free(player->cave);
	cave = t_build_arena(11, 11);
	player->cave = cave_new(11, 11);
	player_place(cave, player, loc(2, 5));
	character_dungeon = true;
	near = t_add_monster(cave, loc(4, 5), "wolf");
	far = t_add_monster(cave, loc(7, 5), "warg");
	undead = t_add_monster(cave, loc(3, 4), "skeleton kobold");
	mflag_on(near->mflag, MFLAG_VISIBLE);
	mflag_on(far->mflag, MFLAG_VISIBLE);
	mflag_on(undead->mflag, MFLAG_VISIBLE);
	sqinfo_on(square(cave, near->grid)->info, SQUARE_VIEW);
	sqinfo_on(square(cave, far->grid)->info, SQUARE_VIEW);
	sqinfo_on(square(cave, undead->grid)->info, SQUARE_VIEW);

	require(crush && random_crush && multidice_crush && drain && bite && random);
	require(charoutput_effect_damage(crush, NULL, 0, &avg, &min));
	eq(avg, 18); eq(min, 18);
	near->hp = 17;
	require(charoutput_effect_damage(crush, near, 0, &avg, &min));
	eq(avg, 18); eq(min, 18);
	near->hp = 18;
	require(!charoutput_effect_damage(crush, near, 0, &avg, &min));
	near->hp = 4;
	require(charoutput_effect_damage(random_crush, near, 0, &avg, &min));
	require(avg > 1.833 && avg < 1.834);
	eq(min, 0);
	near->hp = 7;
	require(charoutput_effect_damage(multidice_crush, near, 0, &avg, &min));
	require(avg > 3.888 && avg < 3.890);
	eq(min, 0);

	require(charoutput_effect_damage(drain, near, 0, &avg, &min));
	eq(avg, 18); eq(min, 18);
	require(!charoutput_effect_damage(drain, undead, 0, &avg, &min));
	rf_on(near->race->flags, RF_NONLIVING);
	require(!charoutput_effect_damage(drain, near, 0, &avg, &min));
	rf_off(near->race->flags, RF_NONLIVING);
	sqinfo_off(square(cave, near->grid)->info, SQUARE_VIEW);
	require(charoutput_effect_damage(drain, near, 0, &avg, &min));
	eq(avg, 18); eq(min, 18);
	sqinfo_on(square(cave, near->grid)->info, SQUARE_VIEW);
	square_set_feat(cave, loc(3, 5), FEAT_GRANITE);
	require(!los(cave, player->grid, near->grid));
	require(charoutput_effect_damage(crush, near, 0, &avg, &min));
	eq(avg, 18); eq(min, 18);
	square_set_feat(cave, loc(3, 5), FEAT_FLOOR);

	require(charoutput_effect_damage(bite, near, 50, &avg, &min));
	eq(avg, 18); eq(min, 18);
	require(charoutput_effect_damage(bite, far, 0, &avg, &min));
	eq(avg, 18); eq(min, 18);
	require(!charoutput_effect_damage(bite, undead, 0, &avg, &min));
	for (d = 0; d < 8; ++d) {
		struct loc grid = loc_sum(near->grid, ddgrid_ddd[d]);
		if (!square(cave, grid)->mon)
			square_add_web(cave, grid);
	}
	require(charoutput_effect_damage(bite, near, 0, &avg, &min));
	eq(avg, 18); eq(min, 18);
	require(charoutput_effect_damage(random, NULL, 0, &avg, &min));
	eq(avg, 18); eq(min, 18);

	free_effect(random);
	free_effect(bite);
	free_effect(drain);
	free_effect(multidice_crush);
	free_effect(random_crush);
	free_effect(crush);
	ok;
}

static int test_iterate1(void *state)
{
	struct simple_effect ea[] = {
		{ EF_DAMAGE, 0, 0, "NONE", "0" },
		{ EF_RANDOM, 0, 0, "NONE", "3" },
		{ EF_DAMAGE, 0, 0, "NONE", "1" },
		{ EF_HEAL_HP, 0, 0, "NONE", "2" },
		{ EF_TIMED_INC, 0, 0, "BOLD", "10" },
		{ EF_DAMAGE, 0, 0, "NONE", "1" },
		{ EF_SELECT, 0, 0, "NONE", "2" },
		{ EF_TIMED_INC, 0, 0, "STUN", "5" },
		{ EF_TIMED_INC, 0, 0, "FAST", "5" },
		{ EF_HEAL_HP, 0, 0, "NONE", "2" },
	};
	struct effect *ec = build_effect_chain(ea, (int)N_ELEMENTS(ea));
	/* This is a flat array for the effect addresses in the chain. */
	int namax = 10, nacurr = 0;
	struct effect **a = mem_alloc(namax * sizeof(*a));
	/* This is a flat array for the effect address from iteration. */
	int naimax = 10, naicurr = 0;
	struct effect **ai = mem_alloc(naimax * sizeof(*ai));
	/* These as are the expected results as indices into a. */
	const int expected[] = { 0, 1, 5, 6, 9 };
	int i, nmatch;

	if (ec) {
		struct effect *e = ec;

		/* Build up a. */
		while (e) {
			if (nacurr >= namax) {
				namax *= 2;
				a = mem_realloc(a, namax * sizeof(*a));
			}
			a[nacurr] = e;
			++nacurr;
			e = e->next;
		}

		/* Get the iteration results. */
		e = ec;
		while (e) {
			if (naicurr >= naimax) {
				naimax *= 2;
				ai = mem_realloc(ai, naimax * sizeof(*ai));
			}
			ai[naicurr] = e;
			++naicurr;
			e = effect_next(e);
		}
		free_effect(ec);
	}
	for (i = 0, nmatch = 0;
			i < naicurr && i < (int)N_ELEMENTS(expected); ++i) {
		if (ai[i] == a[expected[i]]) {
			++nmatch;
		}
	}
	mem_free(ai);
	mem_free(a);
	require(nmatch == naicurr && nmatch == (int)N_ELEMENTS(expected));
	ok;
}

const char *suite_name = "effects/chain";
struct test tests[] = {
	{ "chain1_execute", test_chain1_execute },
	{ "chain2_execute", test_chain2_execute },
	{ "chain3_execute", test_chain3_execute },
	{ "randomneg_execute", test_randomneg_execute },
	{ "random0_execute", test_random0_execute },
	{ "random1_execute", test_random1_execute },
	{ "random2_execute", test_random2_execute },
	{ "randomover_execute", test_randomover_execute },
	{ "nested_random_execute", test_nested_random_execute },
	{ "test_random_stats", test_random_stats },
	{ "selectneg_execute", test_selectneg_execute },
	{ "select0_execute", test_select0_execute },
	{ "select1_execute", test_select1_execute },
	{ "select2_execute", test_select2_execute },
	{ "selectover_execute", test_selectover_execute },
	{ "nested_select_execute", test_nested_select_execute },
	{ "random_select_damages", test_random_select_damages },
	{ "random_select_avg_damage", test_random_select_avg_damage },
	{ "random_select_projection", test_random_select_projection },
	{ "iterate1", test_iterate1 },
	{ "charoutput_target_damage", test_charoutput_target_damage },
	{ "charoutput_tap_position", test_charoutput_tap_position },
	{ "charoutput_conditional_spells", test_charoutput_conditional_spells },
	{ NULL, NULL }
};
