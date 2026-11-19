/* game/basic.c */

#include "unit-test.h"
#include "unit-test-data.h"
#include "test-utils.h"

#include <stdio.h>
#ifdef WINDOWS
#include <direct.h>
#else
#include <sys/stat.h>
#include <unistd.h>
#endif
#include "cave.h"
#include "cmd-core.h"
#include "game-event.h"
#include "game-world.h"
#include "generate.h"
#include "init.h"
#include "mon-make.h"
#include "obj-gear.h"
#include "obj-knowledge.h"
#include "obj-make.h"
#include "obj-pile.h"
#include "obj-util.h"
#include "savefile.h"
#include "score.h"
#include "save-charoutput.h"
#include "player.h"
#include "player-birth.h"
#include "player-timed.h"
#include "player-util.h"
#include "ui-game.h"
#include "ui-score.h"
#include "ui-term.h"
#include "z-util.h"

static void event_message(game_event_type type, game_event_data *data, void *user) {
	printf("Message: %s\n", data->message.msg);
}

static void println(const char *str) {
	printf("%s\n", str);
}

static int choose_direction(struct chunk *c, struct player *p) {
	int dir = 0;

	while (1) {
		struct loc grid;

		if (dir >= 9) {
			return -1;
		}
		grid.x = p->grid.x + ddx_ddd[dir];
		grid.y = p->grid.y + ddy_ddd[dir];
		if (square_isempty(c, grid)) {
			return ddd[dir];
		}
		++dir;
	}
}

static int reverse_direction(int dir) {
	int rdir[10] = { 5, 9, 8, 7, 6, 5, 4, 3, 2, 1 };

	return (dir >= 0 && dir <= 9) ? rdir[dir] : -1;
}

static void reset_before_load(void) {
	play_again = true;
	wipe_mon_list(cave, player);
	cleanup_angband();
	chunk_list_max = 0;
	init_angband();
	play_again = false;
}

int setup_tests(void **state) {
	/* Register a basic error handler */
	plog_aux = println;

	/* Register some display functions */
	event_add_handler(EVENT_MESSAGE, event_message, NULL);
	event_add_handler(EVENT_INITSTATUS, event_message, NULL);

	/* Init the game */
	set_file_paths();
	init_angband();
#ifdef UNIX
	/* Necessary for creating the randart file. */
	create_needed_dirs();
#endif

	return 0;
}

int teardown_tests(void *state) {
	file_delete("Test1");
	file_delete("TestScore");
	file_delete("TestScoreDead");
	file_delete("TestScoreBroken");
	wipe_mon_list(cave, player);
	cleanup_angband();
	return 0;
}

static int test_newgame(void *state) {

	/* Try making a new game */
	eq(player_make_simple(NULL, NULL, "Tester"), true);

	eq(player->is_dead, false);
	prepare_next_level(player);
	on_new_level();
	notnull(cave);
	eq(player->chp, player->mhp);
	eq(player->timed[TMD_FOOD], PY_FOOD_FULL - 1);

	/* Should be all set up to save properly now */
	eq(savefile_save("Test1"), true);

	/* Make sure it saved properly */
	eq(file_exists("Test1"), true);

	ok;
}

static int test_loadgame(void *state) {
	reset_before_load();

	/* Try loading the just-saved game */
	eq(savefile_load("Test1", false), true);

	eq(player->is_dead, false);
	notnull(cave);
	eq(player->chp, player->mhp);
	eq(player->timed[TMD_FOOD], PY_FOOD_FULL - 1);

	ok;
}

static int test_living_save_score(void *state) {
	struct high_score expected, actual;
	ang_file *broken;
	int32_t saved_max_exp = player->max_exp;
	int16_t saved_max_depth = player->max_depth;
	int16_t saved_depth = player->depth;

	player->max_exp = 12345;
	player->max_depth = 20;
	player->depth = 12;
	build_score(&expected, player, ALIVE_HOW, NULL);
	require(savefile_save("TestScore"));
	player->max_exp = saved_max_exp;
	player->max_depth = saved_max_depth;
	player->depth = saved_depth;

	require(savefile_get_living_score("TestScore", &actual));
	require(streq(expected.who, actual.who));
	require(streq(expected.pts, actual.pts));
	require(streq(expected.gold, actual.gold));
	require(streq(expected.turns, actual.turns));
	require(streq(expected.p_r, actual.p_r));
	require(streq(expected.p_c, actual.p_c));
	require(streq(expected.cur_lev, actual.cur_lev));
	require(streq(expected.cur_dun, actual.cur_dun));
	require(streq(expected.max_lev, actual.max_lev));
	require(streq(expected.max_dun, actual.max_dun));
	require(streq(actual.how, ALIVE_HOW));
	require(streq(actual.day, "SAVED"));
	eq(player->max_exp, saved_max_exp);
	eq(player->depth, saved_depth);

	player->is_dead = true;
	require(savefile_save("TestScoreDead"));
	player->is_dead = false;
	require(!savefile_get_living_score("TestScoreDead", &actual));
	require(!savefile_get_living_score("TestScoreMissing", &actual));
	broken = file_open("TestScoreBroken", MODE_WRITE, FTYPE_RAW);
	notnull(broken);
	require(file_write(broken, "SaveVNLA", 8));
	require(file_close(broken));
	require(!savefile_get_living_score("TestScoreBroken", &actual));
	ok;
}

#ifndef SETGID
static int test_hall_of_fame_living(void *state) {
	term test_term;
	char *old_save_dir = ANGBAND_DIR_SAVE;
	char *old_score_dir = ANGBAND_DIR_SCORES;
	char old_savefile[sizeof(savefile)];
	char old_name[sizeof(player->full_name)];
	char first[81], second[81], third[81], status[81];
	bool old_generated = character_generated;
	wchar_t ch;
	int attr, x, living_attrs[3], current_attrs[3];

	my_strcpy(old_savefile, savefile, sizeof(old_savefile));
	my_strcpy(old_name, player->full_name, sizeof(old_name));
	ANGBAND_DIR_SAVE = ".";
	ANGBAND_DIR_SCORES = "TestScoreMissing";
	path_build(savefile, sizeof(savefile), ".", "Test1");
	my_strcpy(player->full_name, "CurrentTester", sizeof(player->full_name));
	character_generated = true;
	term_init(&test_term, 80, 24, 16);
	Term_activate(&test_term);
	angband_term[0] = &test_term;
	Term_keypress(ESCAPE, 0);
	predict_score(true);

	for (x = 0; x < 3; ++x) {
		Term_what(15, 2 + x, &living_attrs[x], &ch);
		Term_what(15, 6 + x, &current_attrs[x], &ch);
	}

	for (x = 0; x < 80; ++x) {
		Term_what(x, 2, &attr, &ch);
		first[x] = ch ? (char)ch : ' ';
		Term_what(x, 6, &attr, &ch);
		second[x] = ch ? (char)ch : ' ';
		Term_what(x, 10, &attr, &ch);
		third[x] = ch ? (char)ch : ' ';
		Term_what(x, 3, &attr, &ch);
		status[x] = ch ? (char)ch : ' ';
	}
	first[80] = second[80] = third[80] = status[80] = '\0';

	term_nuke(&test_term);
	angband_term[0] = NULL;
	ANGBAND_DIR_SAVE = old_save_dir;
	ANGBAND_DIR_SCORES = old_score_dir;
	my_strcpy(savefile, old_savefile, sizeof(savefile));
	my_strcpy(player->full_name, old_name, sizeof(player->full_name));
	character_generated = old_generated;

	require(strstr(first, "Tester the") != NULL);
	require(strstr(second, "CurrentTester the") != NULL);
	require(strstr(third, "Tester") == NULL);
	require(strstr(status, "Alive on dungeon level 12") != NULL);
	for (x = 0; x < 3; ++x) {
		eq(living_attrs[x], COLOUR_YELLOW);
		eq(current_attrs[x], COLOUR_L_GREEN);
	}
	ok;
}
#endif

static int test_stairs1(void *state) {
	reset_before_load();

	/* Load the saved game */
	eq(savefile_load("Test1", false), true);

	/* Perform normal set up after loading. */
	require(character_dungeon);
	on_new_level();

	cmdq_push(CMD_GO_DOWN);
	run_game_loop();
	eq(player->depth, 1);

	ok;
}

static int test_stairs2(void *state) {
	bool at_stairs = true;
	int dir;

	reset_before_load();

	/* Load the saved game */
	eq(savefile_load("Test1", false), true);

	/* Perform normal set up after loading. */
	require(character_dungeon);
	on_new_level();

	dir = choose_direction(cave, player);
	if (dir >= 0) {
		cmdq_push(CMD_WALK);
		cmd_set_arg_direction(cmdq_peek(), "direction", dir);
		run_game_loop();
		if (!square_monster(cave, loc_sum(player->grid,
				ddgrid[reverse_direction(dir)]))) {
			cmdq_push(CMD_WALK);
			cmd_set_arg_direction(cmdq_peek(), "direction",
				reverse_direction(dir));
			run_game_loop();
		} else {
			/*
			 * A monster got in the way.  Skip testing if can go
			 * down the stairs and report the test was successful.
			 */
			at_stairs = false;
		}
	}
	if (at_stairs) {
		cmdq_push(CMD_GO_DOWN);
		run_game_loop();
		eq(player->depth, 1);
	}

	ok;
}

static int test_drop_pickup(void *state) {
	int dir;

	reset_before_load();

	/* Load the saved game */
	eq(savefile_load("Test1", false), true);

	/* Perform normal set up after loading. */
	require(character_dungeon);
	on_new_level();

	dir = choose_direction(cave, player);
	if (dir >= 0) {
		cmdq_push(CMD_WALK);
		cmd_set_arg_direction(cmdq_peek(), "direction", dir);
		run_game_loop();
		if (player->upkeep->inven[0]->number > 1) {
			cmdq_push(CMD_DROP);
			cmd_set_arg_item(cmdq_peek(), "item",
				player->upkeep->inven[0]);
			cmd_set_arg_number(cmdq_peek(), "quantity", 1);
			run_game_loop();
			eq(square_object(cave, player->grid)->number, 1);
			cmdq_push(CMD_AUTOPICKUP);
			run_game_loop();
		}
		null(square_object(cave, player->grid));
	}

	ok;
}

static int test_drop_eat(void *state) {
	int num = 0;
	int dir;

	reset_before_load();

	/* Load the saved game */
	eq(savefile_load("Test1", false), true);
	num = player->upkeep->inven[0]->number;

	/* Perform normal set up after loading. */
	require(character_dungeon);
	on_new_level();

	dir = choose_direction(cave, player);
	if (dir >= 0) {
		cmdq_push(CMD_WALK);
		cmd_set_arg_direction(cmdq_peek(), "direction", dir);
		run_game_loop();
		cmdq_push(CMD_DROP);
		cmd_set_arg_item(cmdq_peek(), "item", player->upkeep->inven[0]);
		cmd_set_arg_number(cmdq_peek(), "quantity",
					   player->upkeep->inven[0]->number);
		run_game_loop();
		eq(square_object(cave, player->grid)->number, num);
		cmdq_push(CMD_EAT);
		cmd_set_arg_item(cmdq_peek(), "item",
					 square_object(cave, player->grid));
		run_game_loop();
		if (num > 1) {
			eq(square_object(cave, player->grid)->number, num - 1);
		} else {
			null(square_object(cave, player->grid));
		}
	}

	ok;
}

static int test_available_spell_damage(void *state) {
	char directory[64], path[128], line[2048];
	char crush[2048] = "", bite[2048] = "", dispel[2048] = "";
	char sleep[2048] = "", bolt[2048] = "";
	char *old_user_dir = ANGBAND_DIR_USER;
	ang_file *file;
	bool crush_action = false, bite_action = false, dispel_action = false;
	bool target_crush = false, target_bite = false, target_dispel = false;
	bool target_added = false, target_saved = false;
	bool saved, opened, removed_file, removed_dir;
	struct monster *threat;
	int i, j;

	reset_before_load();
	character_generated = false;
	require(player_make_simple("Human", "Necromancer", "Tester"));
	prepare_next_level(player);
	on_new_level();
	player->lev = 23;
	player->csp = 100;
	for (i = 1; i < cave_monster_max(cave); ++i)
		mflag_off(cave_monster(cave, i)->mflag, MFLAG_VISIBLE);

	for (i = 0; i < player->class->magic.num_books; ++i) {
		const struct class_book *book = &player->class->magic.books[i];
		bool needed = false;
		struct object *obj;
		struct object_kind *kind;

		for (j = 0; j < book->num_spells; ++j) {
			if (streq(book->spells[j].name, "Crush") ||
					streq(book->spells[j].name, "Vampire Strike") ||
					streq(book->spells[j].name, "Dispel Life"))
				player->spell_flags[book->spells[j].sidx] |=
					PY_SPELL_LEARNED;
			if (streq(book->spells[j].name, "Crush") ||
					streq(book->spells[j].name, "Vampire Strike"))
				needed = true;
		}
		if (!needed)
			continue;
		kind = lookup_kind(book->tval, book->sval);
		notnull(kind);
		obj = object_new();
		object_prep(obj, kind, 0, MINIMISE);
		obj->known = object_new();
		object_set_base_known(player, obj);
		gear_insert_end(player, obj);
	}

	for (i = 0; i < 1000; ++i) {
		strnfmt(directory, sizeof(directory), "TestCharOutput%d", i);
#ifdef WINDOWS
		if (_mkdir(directory) == 0)
#else
		if (mkdir(directory, 0700) == 0)
#endif
			break;
	}
	require(i < 1000);
	path_build(path, sizeof(path), directory, "CharOutput.txt");
	ANGBAND_DIR_USER = directory;
	saved = save_charoutput();
	ANGBAND_DIR_USER = old_user_dir;
	file = file_open(path, MODE_READ, FTYPE_TEXT);
	opened = file != NULL;
	if (file) {
		while (file_getl(file, line, sizeof(line))) {
			if (strstr(line, "{ action: \"Spell: Crush\""))
				crush_action = true;
			if (strstr(line, "{ action: \"Spell: Vampire Strike\""))
				bite_action = true;
			if (strstr(line, "{ action: \"Spell: Dispel Life\""))
				dispel_action = true;
			if (strstr(line, "{ name: \"Crush\""))
				my_strcpy(crush, line, sizeof(crush));
			if (strstr(line, "{ name: \"Vampire Strike\""))
				my_strcpy(bite, line, sizeof(bite));
			if (strstr(line, "{ name: \"Dispel Life\""))
				my_strcpy(dispel, line, sizeof(dispel));
			if (strstr(line, "{ name: \"Sleep Evil\""))
				my_strcpy(sleep, line, sizeof(sleep));
			if (strstr(line, "{ name: \"Disenchant\""))
				my_strcpy(bolt, line, sizeof(bolt));
		}
		file_close(file);
	}
	character_dungeon = false;
	wipe_mon_list(cave, player);
	cave_free(cave);
	cave_free(player->cave);
	cave = t_build_arena(11, 11);
	player->cave = cave_new(11, 11);
	player_place(cave, player, loc(2, 5));
	character_dungeon = true;
	threat = t_add_monster(cave, loc(7, 5), "blacklock mage");
	threat->hp = threat->maxhp = 38;
	mflag_on(threat->mflag, MFLAG_VISIBLE);
	square_set_feat(cave, loc(4, 5), FEAT_GRANITE);
	target_added = !los(cave, player->grid, threat->grid) &&
		!square_isview(cave, threat->grid);
	if (target_added) {
		ANGBAND_DIR_USER = directory;
		target_saved = save_charoutput();
		ANGBAND_DIR_USER = old_user_dir;
		file = file_open(path, MODE_READ, FTYPE_TEXT);
		if (file) {
			while (file_getl(file, line, sizeof(line))) {
				if (strstr(line, "{ action: \"Spell: Crush\"") &&
						strstr(line, "minDam: 92.00"))
					target_crush = true;
				if (strstr(line, "{ action: \"Spell: Vampire Strike\"") &&
						strstr(line, "minDam: 46.00"))
					target_bite = true;
				if (strstr(line, "{ action: \"Spell: Dispel Life\"") &&
						strstr(line, "minDam: 1.00"))
					target_dispel = true;
			}
			file_close(file);
		}
	}
	removed_file = file_delete(path);
#ifdef WINDOWS
	removed_dir = _rmdir(directory) == 0;
#else
	removed_dir = rmdir(directory) == 0;
#endif

	require(saved && opened && removed_file && removed_dir);
	require(crush_action && bite_action && dispel_action);
	require(target_added && target_saved && target_crush && target_bite &&
		target_dispel);
	require(strstr(crush, "avgDamagePerTarget: 92, minDamagePerTarget: 92"));
	require(strstr(crush, "shape: \"lineOfSight\""));
	require(strstr(crush, "maxSquaresAffected: null"));
	require(strstr(crush, "target HP must be lower than rolled damage"));
	require(strstr(bite, "avgDamagePerTarget: 46, minDamagePerTarget: 46"));
	require(strstr(bite, "closest targetable living monster"));
	require(strstr(dispel, "avgDamagePerTarget: 35, minDamagePerTarget: 1"));
	require(strstr(dispel, "shape: \"lineOfSight\""));
	require(strstr(dispel, "targetRestriction: \"living monsters\""));
	require(sleep[0] && !strstr(sleep, "avgDamagePerTarget"));
	require(strstr(bolt, "avgDamagePerTarget: 57, minDamagePerTarget: 2"));
	ok;
}

static int test_shapechange_attack_action(void *state) {
	char directory[64], path[128], line[2048];
	char *old_user_dir = ANGBAND_DIR_USER;
	ang_file *file;
	struct object_kind *weapon_kind;
	struct object *better_weapon;
	bool found_form_effect = false;
	bool found_current_weapon = false;
	bool found_better_weapon = false;
	bool saved, opened, removed_file, removed_dir;
	int i, j, form_action_count = 0;

	reset_before_load();
	character_generated = false;
	require(player_make_simple("Human", "Druid", "Tester"));
	prepare_next_level(player);
	on_new_level();
	player->lev = 3;
	player->csp = 100;
	weapon_kind = lookup_kind(TV_SWORD, lookup_sval(TV_SWORD, "dagger"));
	notnull(weapon_kind);
	better_weapon = object_new();
	object_prep(better_weapon, weapon_kind, 0, MINIMISE);
	better_weapon->known = object_new();
	object_set_base_known(player, better_weapon);
	better_weapon->dd = better_weapon->known->dd = 5;
	better_weapon->ds = better_weapon->known->ds = 8;
	gear_insert_end(player, better_weapon);

	for (i = 0; i < player->class->magic.num_books; ++i) {
		const struct class_book *book = &player->class->magic.books[i];

		for (j = 0; j < book->num_spells; ++j) {
			if (streq(book->spells[j].name, "Fox Form")) {
				player->spell_flags[book->spells[j].sidx] |=
					PY_SPELL_LEARNED;
			}
		}
	}

	for (i = 0; i < 1000; ++i) {
		strnfmt(directory, sizeof(directory), "TestShapeCharOutput%d", i);
#ifdef WINDOWS
		if (_mkdir(directory) == 0)
#else
		if (mkdir(directory, 0700) == 0)
#endif
			break;
	}
	require(i < 1000);
	path_build(path, sizeof(path), directory, "CharOutput.txt");
	ANGBAND_DIR_USER = directory;
	saved = save_charoutput();
	ANGBAND_DIR_USER = old_user_dir;
	file = file_open(path, MODE_READ, FTYPE_TEXT);
	opened = file != NULL;
	if (file) {
		while (file_getl(file, line, sizeof(line))) {
			if (strstr(line, "{ action: \"Spell: Fox Form\"") &&
					strstr(line, "formEffect: { shape: \"fox\"")) {
				form_action_count++;
				if (strstr(line, "toAC: 3, toHit: -3, toDamage: -3") &&
						strstr(line, "\"strength\": -3") &&
						strstr(line, "\"stealth\": 5") &&
						strstr(line, "expectedDamVsTopThreat:") &&
						strstr(line, "minDam:") &&
						strstr(line, "failChancePct:") &&
						strstr(line, "missChancePct:") &&
						strstr(line, "timeToKill:") &&
						strstr(line, "spCost:") &&
						strstr(line, "expectedDamPerSp:") &&
						strstr(line, "weapon:")) {
					found_form_effect = true;
				}
				if (strstr(line, "wieldBeforeForm: false"))
					found_current_weapon = true;
				if (strstr(line, "Dagger (5d8)") &&
						strstr(line, "wieldBeforeForm: true")) {
					const char *damage_text =
						strstr(line, "expectedDamVsTopThreat: ");
					double expected_damage = 0.0;

					found_better_weapon =
						damage_text &&
						sscanf(damage_text,
							"expectedDamVsTopThreat: %lf",
							&expected_damage) == 1 &&
						expected_damage > 0.0;
				}
			}
		}
		file_close(file);
	}
	removed_file = file_delete(path);
#ifdef WINDOWS
	removed_dir = _rmdir(directory) == 0;
#else
	removed_dir = rmdir(directory) == 0;
#endif

	require(saved && opened && removed_file && removed_dir);
	require(found_form_effect && found_current_weapon &&
		found_better_weapon && form_action_count == 2);
	ok;
}

const char *suite_name = "game/basic";
struct test tests[] = {
	{ "newgame", test_newgame },
	{ "living_save_score", test_living_save_score },
#ifndef SETGID
	{ "hall_of_fame_living", test_hall_of_fame_living },
#endif
	{ "loadgame", test_loadgame },
	{ "stairs1", test_stairs1 },
	{ "stairs2", test_stairs2 },
	{ "droppickup", test_drop_pickup },
	{ "dropeat", test_drop_eat },
	{ "available_spell_damage", test_available_spell_damage },
	{ "shapechange_attack_action", test_shapechange_attack_action },
	{ NULL, NULL }
};
