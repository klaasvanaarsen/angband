/* game/status.c */

#include "unit-test.h"
#include "test-utils.h"
#include <stdio.h>
#include <string.h>
#include "cave.h"
#include "game-event.h"
#include "game-world.h"
#include "init.h"
#include "obj-gear.h"
#include "obj-knowledge.h"
#include "obj-make.h"
#include "obj-pile.h"
#include "obj-util.h"
#include "player.h"
#include "player-birth.h"
#include "player-calcs.h"
#include "player-timed.h"
#include "player-util.h"
#include "trap.h"
#include "ui-display.h"
#include "ui-prefs.h"
#include "ui-term.h"

static term test_term;

int setup_tests(void **state) {
	set_file_paths();
	if (!init_angband())
		return 1;
#ifdef UNIX
	create_needed_dirs();
#endif
	if (!player_make_simple("Human", "Warrior", "Tester")) {
		cleanup_angband();
		return 1;
	}

	cave = t_build_arena(10, 10);
	player->cave = cave_new(10, 10);
	player->grid = loc(4, 4);
	player->depth = cave->depth = player->cave->depth = 1;
	player->upkeep->redraw = 0;
	term_init(&test_term, 160, 24, 256);
	Term_activate(&test_term);
	angband_term[0] = &test_term;
	textui_prefs_init();
	init_display();
	event_signal(EVENT_ENTER_WORLD);
	return 0;
}

int teardown_tests(void *state) {
	event_signal(EVENT_LEAVE_WORLD);
	textui_prefs_free();
	cleanup_angband();
	term_nuke(&test_term);
	angband_term[0] = NULL;
	return 0;
}

static void reset_square(void) {
	square_remove_all_traps(cave, player->grid);
	square_remove_all_traps(player->cave, player->grid);
	sqinfo_wipe(square(cave, player->grid)->info);
	square_set_feat(cave, player->grid, FEAT_MORE);
	square_forget(cave, player->grid);
	player->timed[TMD_BLIND] = 0;
	player->state.cur_light = 2;
}

static int check_status(const char *name, int expected_attr) {
	char expected[31];
	char line[161];
	wchar_t ch;
	char *start;
	int x, attr;

	my_strcpy(expected, name, sizeof(expected) - 1);
	my_strcap(expected);
	my_strcat(expected, " ", sizeof(expected));
	event_signal(EVENT_STATUS);
	for (x = 0; x < 160; ++x) {
		eq(Term_what(x, 23, &attr, &ch), 0);
		line[x] = ch ? (char)ch : ' ';
	}
	line[160] = '\0';
	if (verbose)
		printf("\nstatus: %s\n", line);
	start = strstr(line, expected);
	notnull(start);
	eq(Term_what(start - line, 23, &attr, &ch), 0);
	eq(attr, expected_attr);
	ok;
}

static int test_seen(void *state) {
	reset_square();
	update_view(cave, player);
	require(square_isseen(cave, player->grid));
	require(square_isknown(cave, player->grid));
	if (check_status(f_info[FEAT_MORE].name, f_info[FEAT_MORE].d_attr))
		return 1;

	/* Visible terrain changes still update the status line. */
	square_set_feat(cave, player->grid, FEAT_LAVA);
	square_note_spot(cave, player->grid);
	return check_status(f_info[FEAT_LAVA].name, f_info[FEAT_LAVA].d_attr);
}

static int test_blind(void *state) {
	reset_square();
	player->timed[TMD_BLIND] = 1;
	update_view(cave, player);
	require(!square_isseen(cave, player->grid));
	require(!square_isknown(cave, player->grid));
	return check_status(f_info[FEAT_NONE].name, f_info[FEAT_NONE].d_attr);
}

static int test_unlit(void *state) {
	reset_square();
	player->state.cur_light = 0;
	update_view(cave, player);
	require(!square_isseen(cave, player->grid));
	require(!square_isknown(cave, player->grid));
	return check_status(f_info[FEAT_NONE].name, f_info[FEAT_NONE].d_attr);
}

static int test_remembered(void *state) {
	reset_square();
	square_memorize(cave, player->grid);
	square_set_feat(cave, player->grid, FEAT_FLOOR);
	player->state.cur_light = 0;
	update_view(cave, player);
	require(!square_isseen(cave, player->grid));
	ptreq(square_feat(player->cave, player->grid), &f_info[FEAT_MORE]);
	ptreq(square_feat(cave, player->grid), &f_info[FEAT_FLOOR]);
	return check_status(f_info[FEAT_MORE].name, f_info[FEAT_MORE].d_attr);
}

static int test_mimic(void *state) {
	reset_square();
	square_set_feat(player->cave, player->grid, FEAT_SECRET);
	notnull(f_info[FEAT_SECRET].mimic);
	return check_status(f_info[FEAT_GRANITE].name, f_info[FEAT_GRANITE].d_attr);
}

static int test_hidden_trap(void *state) {
	struct trap_kind *kind = lookup_trap("pit");

	reset_square();
	square_set_feat(cave, player->grid, FEAT_FLOOR);
	square_memorize(cave, player->grid);
	player->timed[TMD_BLIND] = 1;
	player->state.cur_light = 0;
	update_view(cave, player);
	notnull(kind);
	place_trap(cave, player->grid, kind->tidx, 1);
	square_memorize_traps(cave, player->grid);
	notnull(square_trap(cave, player->grid));
	null(square_trap(player->cave, player->grid));
	return check_status(f_info[FEAT_FLOOR].name, f_info[FEAT_FLOOR].d_attr);
}

static int check_known_trap(struct trap_kind *kind) {
	struct grid_data data;

	map_info(player->grid, &data);
	require(!data.in_view);
	notnull(data.trap);
	ptreq(data.trap->kind, kind);
	return check_status(kind->name, kind->d_attr);
}

static int test_remembered_trap(void *state) {
	struct trap_kind *kind = lookup_trap("pit");

	reset_square();
	square_set_feat(cave, player->grid, FEAT_FLOOR);
	square_memorize(cave, player->grid);
	notnull(kind);
	place_trap(cave, player->grid, kind->tidx, 1);
	notnull(square_trap(cave, player->grid));
	trf_on(square_trap(cave, player->grid)->flags, TRF_VISIBLE);
	square_memorize_traps(cave, player->grid);
	notnull(square_trap(player->cave, player->grid));
	if (check_status(kind->name, kind->d_attr))
		return 1;

	/* The map also displays remembered traps while blind or without light. */
	player->timed[TMD_BLIND] = 1;
	update_view(cave, player);
	if (check_known_trap(kind))
		return 1;
	player->timed[TMD_BLIND] = 0;
	player->state.cur_light = 0;
	update_view(cave, player);
	if (check_known_trap(kind))
		return 1;

	/* Forgetting terrain has no effect on trap memory. */
	square_forget(cave, player->grid);
	notnull(square_trap(player->cave, player->grid));
	if (check_known_trap(kind))
		return 1;

	/* Changes outside the player's view do not change remembered traps. */
	sqinfo_off(square(cave, player->grid)->info, SQUARE_SEEN);
	square_remove_all_traps(cave, player->grid);
	notnull(square_trap(player->cave, player->grid));
	return check_known_trap(kind);
}

static int test_disabled_trap(void *state) {
	struct trap_kind *kind = lookup_trap("pit");

	reset_square();
	square_set_feat(cave, player->grid, FEAT_FLOOR);
	square_memorize(cave, player->grid);
	notnull(kind);
	place_trap(cave, player->grid, kind->tidx, 1);
	notnull(square_trap(cave, player->grid));
	trf_on(square_trap(cave, player->grid)->flags, TRF_VISIBLE);
	square_trap(cave, player->grid)->timeout = 50;
	square_memorize_traps(cave, player->grid);
	notnull(square_trap(player->cave, player->grid));
	return check_status(f_info[FEAT_FLOOR].name, f_info[FEAT_FLOOR].d_attr);
}

static bool term_contains(term *t, const char *text) {
	term *old = Term;
	char line[161];
	int x, y, attr;
	wchar_t ch;
	bool found = false;

	Term_activate(t);
	for (y = 0; y < t->hgt && !found; ++y) {
		for (x = 0; x < t->wid; ++x) {
			Term_what(x, y, &attr, &ch);
			line[x] = ch ? (char)ch : ' ';
		}
		line[t->wid] = '\0';
		found = strstr(line, text) != NULL;
	}
	Term_activate(old);
	return found;
}

static int test_recharge_and_recall(void *state) {
	term inventory;
	uint32_t flags[2] = { 0, PW_INVEN };
	struct object_kind *kind = lookup_kind(TV_ROD, 1);
	struct object *rod;
	bool old_generated = character_generated;
	int32_t old_turn = turn;

	notnull(kind);
	rod = object_new();
	object_prep(rod, kind, 0, MINIMISE);
	rod->known = object_new();
	object_set_base_known(player, rod);
	rod->number = 2;
	rod->time.base = 10;
	rod->time.dice = rod->time.sides = rod->time.m_bonus = 0;
	rod->timeout = 15;
	gear_insert_end(player, rod);
	calc_inventory(player);

	term_init(&inventory, 160, 24, 16);
	angband_term[1] = &inventory;
	subwindows_set_flags(flags, 2);
	character_generated = true;
	turn = 11;
	player->word_recall = 4;
	event_signal(EVENT_STATUS);
	event_signal(EVENT_INVENTORY);
	require(term_contains(&test_term, "Recall 4 "));
	require(term_contains(&inventory, "2 charging, 3 turns"));

	player->upkeep->redraw = 0;
	process_world(cave);
	eq(rod->timeout, 13);
	eq(player->word_recall, 3);
	require(player->upkeep->redraw & PR_INVEN);
	require(player->upkeep->redraw & PR_STATUS);
	redraw_stuff(player);
	require(term_contains(&inventory, "2 charging, 2 turns"));
	require(term_contains(&test_term, "Recall 3 "));

	/* The equipment window can also show the inventory when toggled. */
	flags[1] = PW_EQUIP;
	subwindows_set_flags(flags, 2);
	toggle_inven_equip();
	require(term_contains(&inventory, "2 charging, 2 turns"));
	player->upkeep->redraw = 0;
	player->upkeep->running = 3;
	process_world(cave);
	eq(rod->timeout, 11);
	eq(player->word_recall, 2);
	require(player->upkeep->redraw & PR_EQUIP);
	player->upkeep->redraw &= PR_EQUIP | PR_INVEN | PR_STATUS;
	redraw_stuff(player);
	require(term_contains(&inventory, "2 charging, 1 turns"));
	require(term_contains(&test_term, "Recall 2 "));

	player->upkeep->running = 0;
	player_resting_set_count(player, 3);
	player->upkeep->redraw = 0;
	process_world(cave);
	eq(rod->timeout, 9);
	eq(player->word_recall, 1);
	player->upkeep->redraw &= PR_EQUIP | PR_INVEN | PR_STATUS;
	redraw_stuff(player);
	require(term_contains(&inventory, "1 charging, 9 turns"));
	require(term_contains(&test_term, "Recall 1 "));

	player_resting_set_count(player, 0);
	player->upkeep->redraw = 0;
	process_world(cave);
	eq(rod->timeout, 8);
	eq(player->word_recall, 0);
	require(player->upkeep->redraw & PR_STATUS);
	redraw_stuff(player);
	require(term_contains(&inventory, "1 charging, 8 turns"));
	require(!term_contains(&test_term, "Recall "));

	toggle_inven_equip();
	flags[1] = 0;
	subwindows_set_flags(flags, 2);
	term_nuke(&inventory);
	angband_term[1] = NULL;
	character_generated = old_generated;
	turn = old_turn;
	ok;
}

const char *suite_name = "game/status";
struct test tests[] = {
	{ "seen", test_seen },
	{ "blind", test_blind },
	{ "unlit", test_unlit },
	{ "remembered", test_remembered },
	{ "mimic", test_mimic },
	{ "hidden-trap", test_hidden_trap },
	{ "remembered-trap", test_remembered_trap },
	{ "disabled-trap", test_disabled_trap },
	{ "recharge-and-recall", test_recharge_and_recall },
	{ NULL, NULL }
};
