/**
 * \file save-charoutput.c
 * \brief Write short human-readable character synopsis for angband.live
 *
 * Copyright (c) 2020 Eric Branlund
 *
 * This work is free software; you can redistribute it and/or modify it
 * under the terms of either:
 *
 * a) the GNU General Public License as published by the Free Software
 *    Foundation, version 2, or
 *
 * b) the "Angband licence":
 *    This software may be copied and distributed for educational, research,
 *    and not for profit purposes provided that this copyright and statement
 *    are included in all such copies.  Other copyrights may also apply.
 */

#include "save-charoutput.h"
#include "cave.h"
#include "effects-info.h"
#include "effects.h"
#include "game-world.h"
#include "init.h"
#include "mon-attack.h"
#include "mon-list.h"
#include "mon-lore.h"
#include "mon-predicate.h"
#include "mon-spell.h"
#include "mon-timed.h"
#include "monster.h"
#include "obj-desc.h"
#include "obj-gear.h"
#include "obj-info.h"
#include "obj-knowledge.h"
#include "obj-slays.h"
#include "obj-tval.h"
#include "obj-util.h"
#include "player-attack.h"
#include "player-calcs.h"
#include "player-spell.h"
#include "player-timed.h"
#include "player-util.h"
#include "player.h"
#include "project.h"
#include "target.h"
#include "z-file.h"
#include "z-rand.h"
#include "z-util.h"

#include <string.h>

#if defined(__GNUC__) || defined(__clang__)
#pragma GCC poison adjust_dam inven_damage thrust_away project project_p project_m project_o project_f
#pragma GCC poison effect_do effect_simple py_attack do_cmd_fire do_cmd_throw
#pragma GCC poison player_set_timed player_inc_timed inven_carry inven_wield inven_takeoff inven_drop
#pragma GCC poison spell_cast spell_learn calc_spells lore_do_probe lore_treasure lore_update
#undef randint0
#undef randint1
#pragma GCC poison randint0 randint1 randbool
#endif

static bool put_json_string(ang_file *fo, const char *text) {
  const unsigned char *p;

  if (!text)
    text = "";
  if (!file_put(fo, "\""))
    return false;

  p = (const unsigned char *)text;
  while (*p) {
    char tmp[8];

    if (*p == '\\' || *p == '"') {
      tmp[0] = '\\';
      tmp[1] = *p;
      tmp[2] = '\0';
      if (!file_put(fo, tmp))
        return false;
    } else if (*p < 0x20) {
      strnfmt(tmp, sizeof(tmp), "\\u%04x", (unsigned int)*p);
      if (!file_put(fo, tmp))
        return false;
    } else {
      tmp[0] = (char)*p;
      tmp[1] = '\0';
      if (!file_put(fo, tmp))
        return false;
    }

    p++;
  }

  if (!file_put(fo, "\""))
    return false;
  return true;
}

struct danger_profile {
  bool paralyze;
  bool confuse;
  bool blind;
  bool fear;
  bool poison;
  bool acid;
  bool elec;
  bool fire;
  bool cold;
  bool disenchant;
  bool exp_drain;
  bool stat_drain;
  bool hallucinate;
};

struct mitigation_profile {
  bool free_act;
  bool prot_conf;
  bool prot_blind;
  bool prot_fear;
  bool hold_life;
  bool sustain_str;
  bool sustain_int;
  bool sustain_wis;
  bool sustain_dex;
  bool sustain_con;
  bool res_pois;
  bool res_acid;
  bool res_elec;
  bool res_fire;
  bool res_cold;
  bool res_disen;
  bool res_chaos;
};

struct inventory_help_profile {
  bool healing;
  bool escape;
  bool cure_confusion;
  bool cure_blindness;
  bool cure_fear;
  bool cure_poison;
  bool restore_mana;
  bool detect_or_recon;
};

static const char *effect_kind_names[] = {
#define EFFECT(x, a, b, c, d, e, f) #x,
#include "list-effects.h"
#undef EFFECT
};

static int spell_average_damage(const struct class_spell *spell,
                                bool *has_damage);
static bool compute_launcher_state(const struct object *launcher,
                                   struct player_state *state_out);

static bool launcher_matches_ammo(const struct object *launcher,
                                  int ammo_tval) {
  if (!launcher || !launcher->kind)
    return false;

  if (ammo_tval == TV_SHOT)
    return kf_has(launcher->kind->kind_flags, KF_SHOOTS_SHOTS);
  if (ammo_tval == TV_ARROW)
    return kf_has(launcher->kind->kind_flags, KF_SHOOTS_ARROWS);
  if (ammo_tval == TV_BOLT)
    return kf_has(launcher->kind->kind_flags, KF_SHOOTS_BOLTS);

  return false;
}

static bool starts_with(const char *s, const char *prefix) {
  size_t n;

  if (!s || !prefix)
    return false;

  n = strlen(prefix);
  return strncmp(s, prefix, n) == 0;
}

static void put_json_string_array(ang_file *fo, const char *const *items,
                                  const bool *enabled, size_t count) {
  bool first = true;
  size_t i;

  file_put(fo, "[");
  for (i = 0; i < count; i++) {
    if (!enabled[i])
      continue;

    if (!first)
      file_put(fo, ", ");
    (void)put_json_string(fo, items[i]);
    first = false;
  }
  file_put(fo, "]");
}

static void get_known_monster_flags(const struct monster_race *race,
                                    const struct monster_lore *lore,
                                    bitflag known_flags[RF_SIZE]) {
  rf_wipe(known_flags);
  if (!race || !lore)
    return;

  if (lore->all_known) {
    rf_copy(known_flags, race->flags);
    return;
  }

  rf_copy(known_flags, lore->flags);
  rf_inter(known_flags, race->flags);
}

static void get_known_monster_spell_flags(const struct monster_race *race,
                                          const struct monster_lore *lore,
                                          bitflag known_spells[RSF_SIZE]) {
  rsf_wipe(known_spells);
  if (!race || !lore)
    return;

  if (lore->all_known) {
    rsf_copy(known_spells, race->spell_flags);
    return;
  }

  rsf_copy(known_spells, lore->spell_flags);
  rsf_inter(known_spells, race->spell_flags);
}

static bool monster_ac_known(const struct monster_lore *lore) {
  return lore && (lore->armour_known || lore->all_known);
}

static bool monster_hp_known(const struct monster_lore *lore) {
  return lore && (lore->armour_known || lore->all_known);
}

static const char *known_monster_health_desc(const struct monster *mon) {
  int pct;

  if (!mon || mon->maxhp <= 0)
    return "unknown";
  if (mon->hp >= mon->maxhp)
    return "unhurt";

  pct = (100 * mon->hp) / mon->maxhp;
  if (pct >= 60)
    return "somewhat wounded";
  if (pct >= 25)
    return "wounded";
  if (pct >= 10)
    return "badly wounded";
  return "almost dead";
}

static double known_monster_hp_estimate(const struct monster *mon,
                                        const struct monster_lore *lore,
                                        aspect dam_aspect) {
  int pct;
  double frac = 1.0;

  if (!mon || !mon->race || !monster_hp_known(lore) ||
      mon->race->avg_hp <= 0 || mon->maxhp <= 0) {
    return 0.0;
  }

  if (mon->hp >= mon->maxhp) {
    frac = 1.0;
  } else {
    pct = (100 * mon->hp) / mon->maxhp;
    if (pct >= 60) {
      frac = (dam_aspect == MAXIMISE) ? 0.99 : 0.80;
    } else if (pct >= 25) {
      frac = (dam_aspect == MAXIMISE) ? 0.59 : 0.425;
    } else if (pct >= 10) {
      frac = (dam_aspect == MAXIMISE) ? 0.24 : 0.175;
    } else {
      frac = (dam_aspect == MAXIMISE) ? 0.09 : 0.05;
    }
  }

  return MAX(1.0, (double)mon->race->avg_hp * frac);
}

static int known_race_speed(const struct monster_race *race,
                            const struct monster_lore *lore) {
  if (!race)
    return 110;
  if (!lore || (lore->sights == 0 && !lore->all_known))
    return 110;
  return race->speed;
}

static int known_monster_speed(const struct monster *mon,
                               const struct monster_lore *lore) {
  int speed;

  if (!mon || !mon->race)
    return 110;

  speed = known_race_speed(mon->race, lore);
  if (mon->m_timed[MON_TMD_FAST] > 0)
    speed += 10;
  if (mon->m_timed[MON_TMD_SLOW] > 0)
    speed -= 10;
  return speed;
}

static bool lore_blow_is_seen(const struct monster_lore *lore, int idx,
                              const struct monster_blow *blow) {
  if (!lore || !blow)
    return false;
  if (blow->times_seen > 0 || lore->all_known)
    return true;
  if (lore->blow_known && idx >= 0 && idx < z_info->mon_blows_max &&
      lore->blow_known[idx]) {
    return true;
  }
  return false;
}

static bool lore_blow_damage_known(const struct monster_lore *lore, int idx,
                                   const struct monster_blow *blow) {
  if (!lore || !blow)
    return false;
  if (lore->all_known)
    return true;
  if (lore->blow_known && idx >= 0 && idx < z_info->mon_blows_max &&
      lore->blow_known[idx]) {
    return true;
  }
  return false;
}

static void scan_dangerous_attacks(const struct monster_race *race,
                                   const struct monster_lore *lore,
                                   struct danger_profile *danger) {
  const struct monster_blow *blow;
  bitflag known_spells[RSF_SIZE];
  int idx = 0;

  memset(danger, 0, sizeof(*danger));
  if (!race || !lore)
    return;

  for (blow = lore->blows; blow; blow = blow->next, idx++) {
    const char *name;

    if (!lore_blow_is_seen(lore, idx, blow))
      continue;

    name = (blow->effect && blow->effect->name) ? blow->effect->name : NULL;
    if (!name)
      continue;

    if (streq(name, "PARALYZE"))
      danger->paralyze = true;
    if (streq(name, "CONFUSE"))
      danger->confuse = true;
    if (streq(name, "BLIND"))
      danger->blind = true;
    if (streq(name, "TERRIFY"))
      danger->fear = true;
    if (streq(name, "POISON"))
      danger->poison = true;
    if (streq(name, "ACID"))
      danger->acid = true;
    if (streq(name, "ELEC"))
      danger->elec = true;
    if (streq(name, "FIRE"))
      danger->fire = true;
    if (streq(name, "COLD"))
      danger->cold = true;
    if (streq(name, "DISENCHANT"))
      danger->disenchant = true;
    if (starts_with(name, "EXP_"))
      danger->exp_drain = true;
    if (streq(name, "LOSE_ALL") || starts_with(name, "LOSE_")) {
      danger->stat_drain = true;
    }
    if (streq(name, "HALLU"))
      danger->hallucinate = true;
  }

  get_known_monster_spell_flags(race, lore, known_spells);

  if (rsf_has(known_spells, RSF_HOLD))
    danger->paralyze = true;
  if (rsf_has(known_spells, RSF_CONF))
    danger->confuse = true;
  if (rsf_has(known_spells, RSF_BLIND))
    danger->blind = true;
  if (rsf_has(known_spells, RSF_SCARE))
    danger->fear = true;

  if (rsf_has(known_spells, RSF_BO_POIS) ||
      rsf_has(known_spells, RSF_BA_POIS) ||
      rsf_has(known_spells, RSF_BR_POIS)) {
    danger->poison = true;
  }

  if (rsf_has(known_spells, RSF_BO_ACID) ||
      rsf_has(known_spells, RSF_BA_ACID) ||
      rsf_has(known_spells, RSF_BR_ACID)) {
    danger->acid = true;
  }

  if (rsf_has(known_spells, RSF_BO_ELEC) ||
      rsf_has(known_spells, RSF_BA_ELEC) ||
      rsf_has(known_spells, RSF_BR_ELEC) ||
      rsf_has(known_spells, RSF_BE_ELEC)) {
    danger->elec = true;
  }

  if (rsf_has(known_spells, RSF_BO_FIRE) ||
      rsf_has(known_spells, RSF_BA_FIRE) ||
      rsf_has(known_spells, RSF_BR_FIRE)) {
    danger->fire = true;
  }

  if (rsf_has(known_spells, RSF_BO_COLD) ||
      rsf_has(known_spells, RSF_BA_COLD) ||
      rsf_has(known_spells, RSF_BR_COLD)) {
    danger->cold = true;
  }

  if (rsf_has(known_spells, RSF_BR_DISE))
    danger->disenchant = true;

  if (rsf_has(known_spells, RSF_BO_NETH) ||
      rsf_has(known_spells, RSF_BE_NETH) ||
      rsf_has(known_spells, RSF_BR_NETH)) {
    danger->exp_drain = true;
  }

  if (rsf_has(known_spells, RSF_BRAIN_SMASH))
    danger->stat_drain = true;
  if (rsf_has(known_spells, RSF_BR_CHAO))
    danger->hallucinate = true;
}

static void read_player_mitigations(struct mitigation_profile *mitigation) {
  memset(mitigation, 0, sizeof(*mitigation));

  mitigation->free_act = of_has(player->state.flags, OF_FREE_ACT);
  mitigation->prot_conf = of_has(player->state.flags, OF_PROT_CONF);
  mitigation->prot_blind = of_has(player->state.flags, OF_PROT_BLIND);
  mitigation->prot_fear = of_has(player->state.flags, OF_PROT_FEAR);
  mitigation->hold_life = of_has(player->state.flags, OF_HOLD_LIFE);
  mitigation->sustain_str = of_has(player->state.flags, OF_SUST_STR);
  mitigation->sustain_int = of_has(player->state.flags, OF_SUST_INT);
  mitigation->sustain_wis = of_has(player->state.flags, OF_SUST_WIS);
  mitigation->sustain_dex = of_has(player->state.flags, OF_SUST_DEX);
  mitigation->sustain_con = of_has(player->state.flags, OF_SUST_CON);

  mitigation->res_pois = player->state.el_info[ELEM_POIS].res_level > 0;
  mitigation->res_acid = player->state.el_info[ELEM_ACID].res_level > 0;
  mitigation->res_elec = player->state.el_info[ELEM_ELEC].res_level > 0;
  mitigation->res_fire = player->state.el_info[ELEM_FIRE].res_level > 0;
  mitigation->res_cold = player->state.el_info[ELEM_COLD].res_level > 0;
  mitigation->res_disen = player->state.el_info[ELEM_DISEN].res_level > 0;
  mitigation->res_chaos = player->state.el_info[ELEM_CHAOS].res_level > 0;
}

static void classify_item_help(const struct object *obj, const char *name,
                               struct inventory_help_profile *help) {
  memset(help, 0, sizeof(*help));

  if (!obj || !name)
    return;

  if (tval_is_scroll(obj) || tval_is_potion(obj) || tval_is_rod(obj) ||
      tval_is_wand(obj) || tval_is_staff(obj)) {
    if (my_stristr(name, "Cure") || my_stristr(name, "Heal") ||
        my_stristr(name, "Life")) {
      help->healing = true;
    }

    if (my_stristr(name, "Phase Door") || my_stristr(name, "Teleport") ||
        my_stristr(name, "Escape")) {
      help->escape = true;
    }

    if (my_stristr(name, "Confusion")) {
      help->cure_confusion = true;
    }
    if (my_stristr(name, "Blind")) {
      help->cure_blindness = true;
    }
    if (my_stristr(name, "Fear") || my_stristr(name, "Boldness")) {
      help->cure_fear = true;
    }
    if (my_stristr(name, "Poison")) {
      help->cure_poison = true;
    }
    if (my_stristr(name, "Mana")) {
      help->restore_mana = true;
    }
    if (my_stristr(name, "Detect") || my_stristr(name, "Mapping") ||
        my_stristr(name, "Enlightenment") || my_stristr(name, "Probe")) {
      help->detect_or_recon = true;
    }
  }

  if (tval_is_food(obj) || tval_is_mushroom(obj)) {
    if (my_stristr(name, "Cure") || my_stristr(name, "Restore")) {
      help->healing = true;
    }
  }
}

static bool helps_against_top_threat(const struct inventory_help_profile *help,
                                     const struct danger_profile *danger) {
  if (!help || !danger)
    return false;

  if (help->escape)
    return true;
  if (danger->confuse && help->cure_confusion)
    return true;
  if (danger->blind && help->cure_blindness)
    return true;
  if (danger->fear && help->cure_fear)
    return true;
  if (danger->poison && help->cure_poison)
    return true;
  if ((danger->acid || danger->elec || danger->fire || danger->cold ||
       danger->disenchant || danger->exp_drain || danger->stat_drain ||
       danger->hallucinate) &&
      help->healing) {
    return true;
  }

  return false;
}

static int
estimate_max_actions_per_player_turn(int monster_speed) {
  int player_energy;
  int monster_energy;

  if (player->state.speed <= 0)
    return 1;

  player_energy = turn_energy(player->state.speed);
  monster_energy = turn_energy(monster_speed);
  if (player_energy <= 0)
    return 1;

  return MAX(1, (monster_energy + player_energy - 1) / player_energy);
}

static const char *const mon_spell_names[] = {
#define RSF(a, b) #a,
#include "list-mon-spells.h"
#undef RSF
};

static bool is_projecting_effect(const struct effect *effect) {
  if (!effect)
    return false;

  switch (effect->index) {
  case EF_SPOT:
  case EF_SPHERE:
  case EF_BALL:
  case EF_BREATH:
  case EF_ARC:
  case EF_SHORT_BEAM:
  case EF_SWARM:
  case EF_STRIKE:
  case EF_STAR:
  case EF_STAR_BALL:
  case EF_BOLT:
  case EF_BEAM:
  case EF_BOLT_OR_BEAM:
  case EF_LINE:
  case EF_BOLT_STATUS_DAM:
  case EF_BOLT_AWARE:
  case EF_PROJECT_LOS:
  case EF_PROJECT_LOS_AWARE:
    return true;
  default:
    return false;
  }
}

/* Read-only equivalent of player_apply_damage_reduction() preserving any
 * fractional component when averaging. */
static double apply_player_dr(const struct player *p, double dam) {
  int idam;
  int dr_dam;

  if (!p || dam <= 0.0)
    return 0.0;

  idam = (int)dam;
  dr_dam = player_apply_damage_reduction((struct player *)p, idam);
  return MAX(0.0, dam - (double)(idam - dr_dam));
}

/* Read-only equivalent of adjust_dam(): computes elemental resistance and
 * vulnerability scaling without calling equip_learn_element() or minus_ac().
 * Also accounts for ELEM_COLD protecting against PROJ_ICE. */
static double adjust_player_elem_damage_exact(const struct player *p, int type,
                                              double dam, aspect dam_aspect) {
  int elem = type;
  int resist;
  int min_denom;
  int max_denom;
  int i;

  if (!p || dam <= 0.0)
    return 0.0;
  if (type < 0 || type >= ELEM_MAX)
    return dam;

  resist = p->state.el_info[elem].res_level;
  if (type == PROJ_ICE && resist == 0) {
    elem = ELEM_COLD;
    resist = p->state.el_info[ELEM_COLD].res_level;
  }

  if (resist == 3)
    return 0.0;
  if (resist == -1)
    return dam + dam / 3.0;
  if (resist <= 0)
    return dam;

  min_denom = randcalc(projections[elem].denominator, 0, MINIMISE);
  max_denom = randcalc(projections[elem].denominator, 0, MAXIMISE);
  if (min_denom <= 0)
    min_denom = 1;
  if (max_denom < min_denom)
    max_denom = min_denom;

  if (dam_aspect == MAXIMISE) {
    for (i = 0; i < resist; i++) {
      dam = (dam * projections[elem].numerator) / (double)min_denom;
    }
  } else if (dam_aspect == MINIMISE) {
    for (i = 0; i < resist; i++) {
      dam = (dam * projections[elem].numerator) / (double)max_denom;
    }
  } else {
    int count = max_denom - min_denom + 1;
    for (i = 0; i < resist; i++) {
      double sum = 0.0;
      int d;
      for (d = min_denom; d <= max_denom; d++) {
        sum += (dam * projections[elem].numerator) / (double)d;
      }
      dam = sum / (double)count;
    }
  }

  return dam;
}

/* Computes the mitigated damage of a single monster melee blow against the
 * current player for either AVERAGE or MAXIMISE. */
static double estimate_blow_damage_for_aspect(
    const struct monster_race *race, const struct monster *mon,
    const struct monster_blow *blow, aspect dam_aspect, bool apply_stun) {
  const char *ename;
  double dam;
  int ac;

  if (!race || !blow || !blow->effect)
    return 0.0;

  ename = blow->effect->name ? blow->effect->name : "NONE";
  if (streq(ename, "NONE"))
    return 0.0;

  if (dam_aspect == MAXIMISE) {
    dam = (double)(blow->dice.base + blow->dice.dice * blow->dice.sides +
                   blow->dice.m_bonus);
  } else {
    dam = blow->dice.base + blow->dice.dice * (blow->dice.sides + 1) / 2.0 +
          blow->dice.m_bonus;
  }
  if (dam <= 0.0)
    return 0.0;

  if (apply_stun && mon && mon->m_timed[MON_TMD_STUN]) {
    dam = dam * (100.0 - STUN_DAM_REDUCTION) / 100.0;
  }

  ac = player->state.ac + player->state.to_a;

  if (streq(ename, "HURT") || streq(ename, "SHATTER")) {
    int idam = (int)dam;
    int adj_ac = adjust_dam_armor(idam, ac);
    dam = MAX(0.0, dam - (double)(idam - adj_ac));
    return apply_player_dr(player, dam);
  }

  if (streq(ename, "ACID") || streq(ename, "ELEC") || streq(ename, "FIRE") ||
      streq(ename, "COLD") || streq(ename, "POISON")) {
    int elem = ELEM_ACID;

    if (streq(ename, "ELEC"))
      elem = ELEM_ELEC;
    else if (streq(ename, "FIRE"))
      elem = ELEM_FIRE;
    else if (streq(ename, "COLD"))
      elem = ELEM_COLD;
    else if (streq(ename, "POISON"))
      elem = ELEM_POIS;

    if (blow->method && blow->method->phys) {
      int idam = (int)dam;
      int adj_ac = adjust_dam_armor(idam, ac);
      dam = MAX(0.0, dam - (double)(idam - adj_ac));
    }

    dam = adjust_player_elem_damage_exact(player, elem, dam, dam_aspect);
    return apply_player_dr(player, dam);
  }

  return apply_player_dr(player, dam);
}

static bool
estimate_melee_damage_per_player_turn(const struct monster_race *race,
                                      int monster_speed,
                                      const struct monster_lore *lore,
                                      double *avg_per_turn, int *max_per_turn,
                                      double *avg_actions, int *max_actions) {
  bitflag known_flags[RF_SIZE];
  const struct monster_blow *blow;
  double avg_melee_per_action = 0.0;
  double max_melee_per_action = 0.0;
  double turn_multiplier = 1.0;
  int turn_multiplier_max = 1;
  bool has_known_blow = false;
  int idx = 0;

  if (!race || !lore || !avg_per_turn || !max_per_turn || !avg_actions ||
      !max_actions)
    return false;

  get_known_monster_flags(race, lore, known_flags);
  if (rf_has(known_flags, RF_NEVER_BLOW))
    return false;

  for (blow = lore->blows; blow; blow = blow->next, idx++) {
    double avg_hit;
    double max_hit;

    if (!lore_blow_damage_known(lore, idx, blow))
      continue;

    avg_hit =
        estimate_blow_damage_for_aspect(race, NULL, blow, AVERAGE, false);
    max_hit =
        estimate_blow_damage_for_aspect(race, NULL, blow, MAXIMISE, false);

    avg_melee_per_action += avg_hit;
    max_melee_per_action += max_hit;
    has_known_blow = true;
  }

  if (!has_known_blow)
    return false;

  if (player->state.speed > 0) {
    int player_energy = turn_energy(player->state.speed);
    int monster_energy = turn_energy(monster_speed);
    if (player_energy > 0)
      turn_multiplier = (double)monster_energy / (double)player_energy;
  }
  turn_multiplier_max = estimate_max_actions_per_player_turn(monster_speed);

  *avg_actions = turn_multiplier;
  *max_actions = turn_multiplier_max;
  *avg_per_turn = avg_melee_per_action * turn_multiplier;
  *max_per_turn = (int)(max_melee_per_action * turn_multiplier_max);
  return true;
}

static void write_monster_list(ang_file *fo) {
  monster_list_t *list;
  bool first_entry = true;
  size_t i;

  file_put(fo, "  monsterList: [");
  if (player->timed[TMD_IMAGE] > 0) {
    file_put(fo, "],\n");
    return;
  }

  list = monster_list_new();
  if (!list) {
    file_put(fo, "],\n");
    return;
  }

  monster_list_reset(list);
  monster_list_collect(list);
  monster_list_sort(list, monster_list_standard_compare);

  for (i = 0; i < list->entries_size; i++) {
    const monster_list_entry_t *entry = &list->entries[i];
    const struct monster_lore *lore;
    double avg_turn_damage = 0.0;
    int max_turn_damage = 0;
    double avg_actions = 0.0;
    int max_actions = 0;
    bool has_turn_damage;
    int field;
    int count;

    if (!entry->race)
      continue;

    field = (entry->count[MONSTER_LIST_SECTION_LOS] > 0)
                ? MONSTER_LIST_SECTION_LOS
                : MONSTER_LIST_SECTION_ESP;
    count = entry->count[field];
    if (count <= 0)
      continue;

    lore = get_lore(entry->race);
    has_turn_damage = estimate_melee_damage_per_player_turn(
        entry->race, known_race_speed(entry->race, lore), lore,
        &avg_turn_damage, &max_turn_damage, &avg_actions, &max_actions);

    if (first_entry) {
      file_put(fo, "\n");
    } else {
      file_put(fo, ",\n");
    }

    file_put(fo, "    { name: ");
    (void)put_json_string(fo, entry->race->name);
    file_putf(fo, ", count: %d", count);
    if (has_turn_damage) {
      file_putf(fo,
                ", meleeDamagePerPlayerTurn: { average: %.2f, max: %d, "
                "averageActions: %.2f, maxActions: %d }",
                avg_turn_damage, max_turn_damage, avg_actions, max_actions);
      if (count > 1) {
        file_putf(fo,
                  ", groupMeleeDamagePerPlayerTurn: { average: %.2f, max: %d, "
                  "count: %d }",
                  avg_turn_damage * count, max_turn_damage * count, count);
      }
    }
    file_put(fo, " }");

    first_entry = false;
  }

  if (!first_entry)
    file_put(fo, "\n");
  file_put(fo, "  ],\n");

  monster_list_free(list);
}

/* Some monster-damaging effects describe their value as power, not damage. */
static bool spell_effect_damages(const struct effect *effect) {
  if (!effect)
    return false;
  if (effect->index == EF_RANDOM || effect->index == EF_SELECT) {
    const struct effect *child = effect->next;
    int n = dice_evaluate(effect->dice, 0, AVERAGE, NULL);
    int i;

    for (i = 0; child && i < n; i++, child = child->next)
      if (spell_effect_damages(child))
        return true;
    return false;
  }
  if (effect->index == EF_JUMP_AND_BITE || effect->index == EF_BREATH)
    return true;
  if (effect->index == EF_PROJECT_LOS ||
      effect->index == EF_PROJECT_LOS_AWARE) {
    if (effect->subtype >= 0 && effect->subtype < ELEM_MAX)
      return true;
    switch (effect->subtype) {
    case PROJ_LIGHT_WEAK:
    case PROJ_KILL_WALL:
    case PROJ_DISP_UNDEAD:
    case PROJ_DISP_EVIL:
    case PROJ_DISP_ALL:
    case PROJ_MON_DRAIN:
    case PROJ_MON_CRUSH:
      return true;
    default:
      return false;
    }
  }
  return effect_damages(effect);
}

static int spell_effect_avg_damage(const struct effect *effect,
                                   const dice_t *shared_dice) {
  if (effect->index == EF_RANDOM || effect->index == EF_SELECT) {
    const struct effect *child = effect->next;
    int n = dice_evaluate(shared_dice ? shared_dice : effect->dice, 0,
                          AVERAGE, NULL);
    int i, total = 0;

    for (i = 0; child && i < n; i++, child = child->next)
      total += spell_effect_avg_damage(child, shared_dice);
    return i ? total / i : 0;
  }
  if (!spell_effect_damages(effect))
    return 0;
  return dice_evaluate(shared_dice ? shared_dice : effect->dice, 0, AVERAGE,
                       NULL);
}

static int effect_min_damage(const struct effect *effect,
                             const dice_t *shared_dice) {
  if (!effect)
    return 0;

  if (effect->index == EF_RANDOM || effect->index == EF_SELECT) {
    const struct effect *e = effect->next;
    int n = dice_evaluate(shared_dice ? shared_dice : effect->dice, 0, AVERAGE,
                          NULL);
    int i;
    int best = -1;

    for (i = 0; e && i < n; i++, e = e->next) {
      int d = effect_min_damage(e, shared_dice);
      if (best < 0 || d < best)
        best = d;
    }

    return best < 0 ? 0 : best;
  }

  if (!spell_effect_damages(effect))
    return 0;

  return dice_evaluate(shared_dice ? shared_dice : effect->dice, 0, MINIMISE,
                       NULL);
}

/* Evaluates the mitigated damage of a monster spell (flag) for either AVERAGE
 * or MAXIMISE across all nodes in spell->effect, handling breaths, lashes,
 * multi-effect spells (e.g. STORM), and SPELL_POWER-bound dice expressions. */
static double estimate_mon_spell_damage(const struct monster *mon,
                                        const struct monster_lore *lore,
                                        int flag, aspect dam_aspect) {
  const struct monster_spell *spell;
  const struct effect *effect;
  const dice_t *shared_dice = NULL;
  int lore_max;
  int known_max = 0;
  int sum_d_sides = 0;
  int sum_s_dice = 0;
  int base_var_effects = 0;
  int delta;
  double total_dam = 0.0;
  bool has_breath = false;

  if (!mon || !mon->race || flag <= RSF_NONE || flag >= RSF_MAX)
    return 0.0;

  spell = monster_spell_by_index(flag);
  if (!spell || !spell->effect)
    return 0.0;

  /* Check breath / lash first */
  for (effect = spell->effect; effect;
       effect = effect_next((struct effect *)effect)) {
    if (effect->index == EF_BREATH) {
      if (monster_hp_known(lore)) {
        int est_hp = (int)known_monster_hp_estimate(mon, lore, dam_aspect);
        int bdam = breath_dam(effect->subtype, est_hp);
        double adj = adjust_player_elem_damage_exact(player, effect->subtype,
                                                     (double)bdam, dam_aspect);
        total_dam += apply_player_dr(player, adj);
      }
      has_breath = true;
    } else if (effect->index == EF_LASH) {
      const struct monster_blow *blow = lore ? lore->blows : NULL;
      if (blow && lore_blow_damage_known(lore, 0, blow) && blow->effect) {
        double ldam;
        if (dam_aspect == MAXIMISE) {
          ldam = (double)(blow->dice.base + blow->dice.dice * blow->dice.sides +
                          blow->dice.m_bonus);
        } else {
          ldam = blow->dice.base +
                 blow->dice.dice * (blow->dice.sides + 1) / 2.0 +
                 blow->dice.m_bonus;
        }
        if (ldam > 0.0) {
          int ltype = blow->effect->lash_type;
          if (ltype >= 0 && ltype < ELEM_MAX) {
            ldam = adjust_player_elem_damage_exact(player, ltype, ldam,
                                                   dam_aspect);
          }
          total_dam += apply_player_dr(player, ldam);
        }
      }
      return total_dam;
    }
  }
  if (has_breath)
    return total_dam;

  lore_max = mon_spell_lore_damage(flag, mon->race, false);
  if (lore_max <= 0)
    return 0.0;

  /* First pass: inspect dice structure and solve any SPELL_POWER expressions */
  shared_dice = NULL;
  for (effect = spell->effect; effect;
       effect = effect_next((struct effect *)effect)) {
    const dice_t *dice;
    random_value rv;

    if (effect->index == EF_SET_VALUE) {
      shared_dice = effect->dice;
      continue;
    }
    if (effect->index == EF_CLEAR_VALUE) {
      shared_dice = NULL;
      continue;
    }
    if (!spell_effect_damages(effect))
      continue;

    dice = shared_dice ? shared_dice : effect->dice;
    if (!dice)
      continue;

    dice_random_value(dice, &rv);
    known_max += rv.base + rv.dice * rv.sides + rv.m_bonus;

    if (rv.dice == 0 && rv.sides > 0) {
      sum_d_sides += rv.sides;
    } else if (rv.dice > 0 && rv.sides == 0) {
      sum_s_dice += rv.dice;
    } else if (rv.dice > 0 && rv.sides > 0) {
      base_var_effects++;
    }
  }

  delta = lore_max - known_max;
  if (delta < 0)
    delta = 0;

  /* Second pass: compute per-effect AVERAGE or MAXIMISE damage and adjust
   * each projecting node individually for player resistances. */
  shared_dice = NULL;
  for (effect = spell->effect; effect;
       effect = effect_next((struct effect *)effect)) {
    const dice_t *dice;
    random_value rv;
    double eff_dice;
    double eff_sides;
    double eff_base;
    double raw_dam;
    double adj_dam;

    if (effect->index == EF_SET_VALUE) {
      shared_dice = effect->dice;
      continue;
    }
    if (effect->index == EF_CLEAR_VALUE) {
      shared_dice = NULL;
      continue;
    }
    if (!spell_effect_damages(effect))
      continue;

    dice = shared_dice ? shared_dice : effect->dice;
    if (!dice)
      continue;

    dice_random_value(dice, &rv);
    eff_base = (double)rv.base;
    eff_dice = (double)rv.dice;
    eff_sides = (double)rv.sides;

    if (delta > 0) {
      if (rv.dice == 0 && rv.sides > 0 && sum_d_sides > 0) {
        eff_dice = (double)delta / (double)sum_d_sides;
      } else if (rv.dice > 0 && rv.sides == 0 && sum_s_dice > 0) {
        eff_sides = (double)delta / (double)sum_s_dice;
      } else if (base_var_effects > 0) {
        eff_base += (double)delta / (double)base_var_effects;
      }
    }

    if (dam_aspect == MAXIMISE) {
      raw_dam = eff_base + eff_dice * eff_sides + (double)rv.m_bonus;
    } else {
      raw_dam =
          eff_base + eff_dice * (eff_sides + 1.0) / 2.0 + (double)rv.m_bonus;
    }
    if (raw_dam <= 0.0)
      continue;

    if (is_projecting_effect(effect)) {
      adj_dam = adjust_player_elem_damage_exact(player, effect->subtype,
                                                raw_dam, dam_aspect);
    } else {
      adj_dam = raw_dam;
    }

    total_dam += apply_player_dr(player, adj_dam);
  }

  return total_dam;
}

/* Writes the highest known spell damage the monster can deal in one player
 * turn, after the player's resistances. */
static int estimate_max_special_damage_per_player_turn(
    const struct monster *mon, const struct monster_lore *lore,
    int *best_flag_out, int *best_dam_out, int *max_actions_out) {
  bitflag known_spells[RSF_SIZE];
  int best_dam = 0;
  int best_flag = RSF_NONE;
  int max_actions;
  int flag;

  if (best_flag_out)
    *best_flag_out = RSF_NONE;
  if (best_dam_out)
    *best_dam_out = 0;
  if (max_actions_out)
    *max_actions_out = 1;
  if (!mon || !mon->race || !lore)
    return 0;

  get_known_monster_spell_flags(mon->race, lore, known_spells);
  for (flag = rsf_next(known_spells, FLAG_START); flag != FLAG_END;
       flag = rsf_next(known_spells, flag + 1)) {
    int dam;

    if (flag <= RSF_NONE || flag >= RSF_MAX)
      continue;

    dam = (int)estimate_mon_spell_damage(mon, lore, flag, MAXIMISE);
    if (dam > best_dam) {
      best_dam = dam;
      best_flag = flag;
    }
  }

  if (best_flag == RSF_NONE)
    return 0;

  max_actions =
      estimate_max_actions_per_player_turn(known_monster_speed(mon, lore));

  if (best_flag_out)
    *best_flag_out = best_flag;
  if (best_dam_out)
    *best_dam_out = best_dam;
  if (max_actions_out)
    *max_actions_out = max_actions;
  return best_dam * max_actions;
}

static double estimate_avg_melee_damage_per_action(
    const struct monster *mon, const struct monster_lore *lore) {
  bitflag known_flags[RF_SIZE];
  const struct monster_blow *blow;
  double avg_melee_per_action = 0.0;
  int player_ac;
  int idx = 0;

  if (!mon || !mon->race || !lore)
    return 0.0;

  get_known_monster_flags(mon->race, lore, known_flags);
  if (rf_has(known_flags, RF_NEVER_BLOW))
    return 0.0;

  player_ac = player->state.ac + player->state.to_a;

  for (blow = lore->blows; blow; blow = blow->next, idx++) {
    double avg_hit;
    int to_hit;
    random_chance hit;
    double hit_prob;

    if (!lore_blow_damage_known(lore, idx, blow))
      continue;

    avg_hit = estimate_blow_damage_for_aspect(mon->race, mon, blow, AVERAGE,
                                              true);
    if (avg_hit <= 0.0)
      continue;

    if (blow->effect && streq(blow->effect->name, "NONE")) {
      hit_prob = 1.0;
    } else {
      to_hit = chance_of_monster_hit_base(mon->race, blow->effect);
      if (mon->m_timed[MON_TMD_STUN]) {
        to_hit = to_hit * (100 - STUN_HIT_REDUCTION) / 100;
      }
      hit_chance(&hit, to_hit, player_ac);
      hit_prob = random_chance_scaled(hit, 1000) / 1000.0;
    }

    avg_melee_per_action += avg_hit * hit_prob;
  }

  /* Protection from evil repels evil monsters with probability (lev + 49)/100
   * when player->lev >= rlev. */
  if (avg_melee_per_action > 0.0 && player->timed[TMD_PROTEVIL] > 0 &&
      rf_has(known_flags, RF_EVIL)) {
    int rlev = (lore->sights > 0 || lore->all_known)
                   ? MAX(mon->race->level, 1)
                   : 1;
    if (player->lev >= rlev) {
      double repel_prob = (double)(player->lev + 49) / 100.0;
      if (repel_prob > 1.0)
        repel_prob = 1.0;
      if (repel_prob < 0.0)
        repel_prob = 0.0;
      avg_melee_per_action *= (1.0 - repel_prob);
    }
  }

  return avg_melee_per_action;
}

static int estimate_monster_spell_failrate(const struct monster *mon,
                                           const struct monster_lore *lore) {
  bitflag known_flags[RF_SIZE];
  int power;
  int failrate = 0;

  if (!mon || !mon->race || !lore)
    return 0;

  get_known_monster_flags(mon->race, lore, known_flags);
  if (rf_has(known_flags, RF_STUPID))
    return 0;

  power = lore->all_known ? MIN(mon->race->spell_power, 1) : 1;
  failrate = 25 - (power + 3) / 4;
  if (mon->m_timed[MON_TMD_FEAR])
    failrate += 20;
  if (mon->m_timed[MON_TMD_CONF] || mon->m_timed[MON_TMD_DISEN])
    failrate += 50;

  if (failrate < 0)
    failrate = 0;
  if (failrate > 100)
    failrate = 100;
  return failrate;
}

/* Estimates expected damage per monster action based on observed recall info:
 * - Uses spell/innate cast frequencies when revealed in recall (or a recall
 *   fallback if spells were seen before frequencies were learned).
 * - Models make_ranged_attack()'s priority: non-innate spells first, innate
 *   attacks second, melee on the remaining probability.
 * - Averages uniformly over all usable spells in each pool (including
 *   non-damaging spells), with non-innate spell failrate and spell hit check. */
static double estimate_expected_monster_damage_per_action(
    const struct monster *mon, const struct monster_lore *lore,
    double *avg_ranged_given_ranged_out, double *p_ranged_out,
    double *avg_melee_out) {
  bitflag known_flags[RF_SIZE];
  bitflag known_spells[RSF_SIZE];
  int non_innate_count = 0;
  int innate_count = 0;
  double non_innate_dam_sum = 0.0;
  double innate_dam_sum = 0.0;
  double p_spell = 0.0;
  double p_innate = 0.0;
  double p_non_innate_eff;
  double p_innate_eff;
  double p_ranged;
  double p_melee;
  double avg_non_innate = 0.0;
  double avg_innate = 0.0;
  double avg_melee;
  double non_innate_success;
  int max_range;
  int player_ac;
  int flag;
  int known_spell_power;
  bitflag bolt_mask[RSF_SIZE];

  if (avg_ranged_given_ranged_out)
    *avg_ranged_given_ranged_out = 0.0;
  if (p_ranged_out)
    *p_ranged_out = 0.0;
  if (avg_melee_out)
    *avg_melee_out = 0.0;

  if (!mon || !mon->race || !lore)
    return 0.0;

  avg_melee = estimate_avg_melee_damage_per_action(mon, lore);
  if (avg_melee_out)
    *avg_melee_out = avg_melee;

  get_known_monster_flags(mon->race, lore, known_flags);
  get_known_monster_spell_flags(mon->race, lore, known_spells);

  max_range = (z_info && z_info->max_range > 0) ? z_info->max_range : 20;
  player_ac = player->state.ac + player->state.to_a;
  non_innate_success =
      1.0 - estimate_monster_spell_failrate(mon, lore) / 100.0;
  known_spell_power = lore->all_known
                          ? MAX(mon->race->spell_power, 1)
                          : ((lore->sights > 0) ? MAX(mon->race->level, 1) : 1);

  if (mon->cdis <= max_range) {
    bool can_project_bolt =
        projectable(cave, mon->grid, player->grid, PROJECT_STOP);
    bool stupid = rf_has(known_flags, RF_STUPID);

    rsf_wipe(bolt_mask);
    create_mon_spell_mask(bolt_mask, RST_BOLT, RST_NONE);

    for (flag = rsf_next(known_spells, FLAG_START); flag != FLAG_END;
         flag = rsf_next(known_spells, flag + 1)) {
      const struct monster_spell *spell;
      double dam;
      double hit_prob = 1.0;
      bool innate;

      if (flag <= RSF_NONE || flag >= RSF_MAX)
        continue;

      if (!stupid) {
        if (flag == RSF_HEAL && mon->hp >= mon->maxhp)
          continue;
        if (rsf_has(bolt_mask, flag) && !can_project_bolt)
          continue;
      }

      spell = monster_spell_by_index(flag);
      dam = estimate_mon_spell_damage(mon, lore, flag, AVERAGE);
      if (dam > 0.0 && spell && spell->hit < 100) {
        int to_hit = spell->hit + known_spell_power * 3;
        random_chance hit;
        if (mon->m_timed[MON_TMD_STUN]) {
          to_hit = to_hit * (100 - STUN_HIT_REDUCTION) / 100;
        }
        hit_chance(&hit, to_hit, player_ac);
        hit_prob = random_chance_scaled(hit, 1000) / 1000.0;
      }

      innate = mon_spell_is_innate(flag);
      if (innate) {
        innate_count++;
        innate_dam_sum += dam * hit_prob;
      } else {
        non_innate_count++;
        non_innate_dam_sum += dam * hit_prob * non_innate_success;
      }
    }
  }

  if (non_innate_count > 0) {
    avg_non_innate = non_innate_dam_sum / (double)non_innate_count;
    if (lore->spell_freq_known || lore->all_known) {
      p_spell = mon->race->freq_spell / 100.0;
    } else {
      p_spell = MIN(0.5, 0.15 + lore->cast_spell * 0.05);
    }
    if (player->timed[TMD_TAUNT])
      p_spell *= 0.5;
  }

  if (innate_count > 0) {
    avg_innate = innate_dam_sum / (double)innate_count;
    if (lore->innate_freq_known || lore->all_known) {
      p_innate = mon->race->freq_innate / 100.0;
    } else {
      p_innate = MIN(0.5, 0.15 + lore->cast_innate * 0.05);
    }
    if (player->timed[TMD_TAUNT])
      p_innate *= 0.5;
  }

  if (p_spell < 0.0)
    p_spell = 0.0;
  if (p_spell > 1.0)
    p_spell = 1.0;
  if (p_innate < 0.0)
    p_innate = 0.0;
  if (p_innate > 1.0)
    p_innate = 1.0;

  p_non_innate_eff = p_spell;
  p_innate_eff = (1.0 - p_spell) * p_innate;
  p_ranged = p_non_innate_eff + p_innate_eff;
  p_melee = 1.0 - p_ranged;

  if (p_ranged_out)
    *p_ranged_out = p_ranged;
  if (avg_ranged_given_ranged_out && p_ranged > 0.0) {
    *avg_ranged_given_ranged_out =
        (p_non_innate_eff * avg_non_innate + p_innate_eff * avg_innate) /
        p_ranged;
  }

  return p_non_innate_eff * avg_non_innate + p_innate_eff * avg_innate +
         p_melee * avg_melee;
}

static double simulate_rounds_until_death(
    int m_energy_start, bool immediate_first_action, int player_gain,
    int monster_gain, int move_energy, int steps_to_melee, double p_ranged,
    double ranged_action_damage, double engaged_action_damage) {
  int p_energy = 0;
  int m_energy = m_energy_start;
  double steps_left = (double)MAX(0, steps_to_melee);
  double prev_damage = 0.0;
  double cum_damage = 0.0;
  int round;

  for (round = 1; round <= 10000; round++) {
    int actions_in_round = 0;
    int ticks;
    int p_energy_end;
    int m_energy_total;
    double round_damage = 0.0;
    int a;

    if (round == 1 && immediate_first_action) {
      actions_in_round = 1;
    } else {
      while (m_energy >= move_energy) {
        m_energy -= move_energy;
        actions_in_round++;
      }
    }

    ticks = (move_energy - p_energy + player_gain - 1) / player_gain;
    p_energy_end = p_energy + ticks * player_gain;
    m_energy_total = m_energy + ticks * monster_gain;

    if (m_energy_total > p_energy_end) {
      int extra_actions =
          (m_energy_total - p_energy_end - 1) / move_energy + 1;
      actions_in_round += extra_actions;
      m_energy = m_energy_total - extra_actions * move_energy;
    } else {
      m_energy = m_energy_total;
    }
    p_energy = p_energy_end - move_energy;

    for (a = 0; a < actions_in_round; a++) {
      if (steps_left > 0.0 && p_ranged < 1.0) {
        double move_prob = 1.0 - p_ranged;
        if (steps_left >= move_prob) {
          round_damage += p_ranged * ranged_action_damage;
          steps_left -= move_prob;
        } else {
          double frac_closing = steps_left / move_prob;
          double frac_engaged = 1.0 - frac_closing;
          round_damage += frac_closing * (p_ranged * ranged_action_damage) +
                          frac_engaged * engaged_action_damage;
          steps_left = 0.0;
        }
      } else {
        round_damage += engaged_action_damage;
      }
    }

    prev_damage = cum_damage;
    cum_damage += round_damage;

    if (cum_damage >= (double)player->chp) {
      return (double)(round - 1) +
             ((double)player->chp - prev_damage) / round_damage;
    }
  }

  if (engaged_action_damage <= 0.0)
    return 999.9;

  {
    double dmg_per_round =
        engaged_action_damage * (double)monster_gain / (double)player_gain;
    return 10000.0 + ((double)player->chp - cum_damage) / dmg_per_round;
  }
}

static void write_max_special_damage(ang_file *fo, const struct monster *mon,
                                     const struct monster_lore *lore) {
  int best_dam;
  int best_flag;
  int max_actions;
  int total = estimate_max_special_damage_per_player_turn(
      mon, lore, &best_flag, &best_dam, &max_actions);

  if (best_flag == RSF_NONE)
    return;
  file_put(fo, ", maxSpecialDamagePerPlayerRound: { spell: ");
  (void)put_json_string(fo, mon_spell_names[best_flag]);
  file_putf(fo, ", damagePerCast: %d, maxCasts: %d, total: %d }", best_dam,
            max_actions, total);
}

static int estimate_max_melee_damage_per_action(
    const struct monster *mon, const struct monster_lore *lore) {
  bitflag known_flags[RF_SIZE];
  const struct monster_blow *blow;
  double max_melee_per_action = 0.0;
  int idx = 0;

  if (!mon || !mon->race || !lore)
    return 0;

  get_known_monster_flags(mon->race, lore, known_flags);
  if (rf_has(known_flags, RF_NEVER_BLOW))
    return 0;

  /* In Vanilla Angband, TMD_PROTEVIL always repels evil monsters when
   * player->lev > 50 and player->lev >= rlev (randint0(100) + lev > 50). */
  if (player->timed[TMD_PROTEVIL] > 0 && rf_has(known_flags, RF_EVIL)) {
    int rlev = (lore->sights > 0 || lore->all_known)
                   ? MAX(mon->race->level, 1)
                   : 1;
    if (player->lev > 50 && player->lev >= rlev)
      return 0;
  }

  for (blow = lore->blows; blow; blow = blow->next, idx++) {
    double max_hit;

    if (!lore_blow_damage_known(lore, idx, blow))
      continue;

    max_hit = estimate_blow_damage_for_aspect(mon->race, mon, blow, MAXIMISE,
                                              false);
    if (max_hit > 0.0)
      max_melee_per_action += max_hit;
  }

  return (int)max_melee_per_action;
}

static int estimate_max_monster_damage_per_action(
    const struct monster *mon, const struct monster_lore *lore) {
  int max_melee;
  int max_special = 0;

  if (!mon || !mon->race || !lore)
    return 0;

  max_melee = estimate_max_melee_damage_per_action(mon, lore);
  (void)estimate_max_special_damage_per_player_turn(mon, lore, NULL,
                                                    &max_special, NULL);

  return MAX(max_melee, max_special);
}

static bool estimate_worst_rounds_until_death(
    const struct monster *mon, const struct monster_lore *lore,
    double *rounds_out) {
  int max_action_damage;
  int player_gain;
  int monster_gain;
  int move_energy;

  if (rounds_out)
    *rounds_out = 999.9;

  if (!mon || !mon->race || !lore)
    return false;

  max_action_damage = estimate_max_monster_damage_per_action(mon, lore);
  if (max_action_damage <= 0)
    return false;

  if (player->chp <= 0) {
    if (rounds_out)
      *rounds_out = 0.0;
    return true;
  }

  if (player->state.speed <= 0) {
    if (rounds_out)
      *rounds_out = (double)player->chp / max_action_damage;
    return true;
  }

  player_gain = turn_energy(player->state.speed);
  monster_gain = turn_energy(known_monster_speed(mon, lore));
  if (player_gain <= 0) {
    if (rounds_out)
      *rounds_out = (double)player->chp / max_action_damage;
    return true;
  }
  if (monster_gain <= 0)
    return false;

  move_energy = (z_info && z_info->move_energy > 0) ? z_info->move_energy : 100;

  if (rounds_out) {
    *rounds_out = simulate_rounds_until_death(
        0, true, player_gain, monster_gain, move_energy, 0, 1.0,
        (double)max_action_damage, (double)max_action_damage);
  }
  return true;
}

static double estimate_expected_rounds_until_death(
    const struct monster *mon, const struct monster_lore *lore) {
  double avg_action_damage;
  double avg_ranged = 0.0;
  double p_ranged = 0.0;
  double avg_melee = 0.0;
  int steps_to_melee = 0;
  int player_gain;
  int monster_gain;
  int move_energy;
  double total_rounds = 0.0;
  int m0;

  if (!mon || !mon->race || !lore)
    return 999.9;

  avg_action_damage = estimate_expected_monster_damage_per_action(
      mon, lore, &avg_ranged, &p_ranged, &avg_melee);
  if (avg_action_damage <= 0.0)
    return 999.9;

  if (mon->cdis > 1 && avg_melee > 0.0 && p_ranged < 1.0)
    steps_to_melee = mon->cdis - 1;

  if (player->chp <= 0)
    return 0.0;

  if (player->state.speed <= 0)
    return (double)player->chp / avg_action_damage;

  player_gain = turn_energy(player->state.speed);
  monster_gain = turn_energy(known_monster_speed(mon, lore));
  if (player_gain <= 0)
    return (double)player->chp / avg_action_damage;
  if (monster_gain <= 0)
    return 999.9;

  move_energy = (z_info && z_info->move_energy > 0) ? z_info->move_energy : 100;

  for (m0 = 1; m0 < move_energy; m0++) {
    total_rounds += simulate_rounds_until_death(
        m0, false, player_gain, monster_gain, move_energy, steps_to_melee,
        p_ranged, avg_ranged, avg_action_damage);
  }
  total_rounds += simulate_rounds_until_death(
      0, true, player_gain, monster_gain, move_energy, steps_to_melee,
      p_ranged, avg_ranged, avg_action_damage);

  return total_rounds / (double)move_energy;
}

/* Writes the known lore of a monster as fields of an enclosing object. */
static void write_monster_recall_fields(ang_file *fo,
                                        const struct monster *mon) {
  const struct monster_lore *lore;
  const struct monster_blow *blow;
  double avg_turn_damage = 0.0;
  int max_turn_damage = 0;
  double avg_actions = 0.0;
  int max_actions = 0;
  bool has_turn_damage;
  bool first_blow = true;
  int idx = 0;

  if (!mon || !mon->race)
    return;

  lore = get_lore(mon->race);
  if (!lore)
    return;

  if (monster_ac_known(lore))
    file_putf(fo, ", knownArmorClass: %d", mon->race->ac);

  has_turn_damage = estimate_melee_damage_per_player_turn(
      mon->race, known_monster_speed(mon, lore), lore, &avg_turn_damage,
      &max_turn_damage, &avg_actions, &max_actions);

  file_put(fo, ", knownMeleeAttacks: [");
  for (blow = lore->blows; blow; blow = blow->next, idx++) {
    if (!lore_blow_is_seen(lore, idx, blow))
      continue;

    if (!first_blow)
      file_put(fo, ", ");

    file_put(fo, "{ method: ");
    (void)put_json_string(fo, blow->method ? blow->method->name : "");
    file_put(fo, ", effect: ");
    (void)put_json_string(fo, blow->effect ? blow->effect->name : "");

    if (lore_blow_damage_known(lore, idx, blow)) {
      double avg_hit = blow->dice.base +
                       blow->dice.dice * (blow->dice.sides + 1) / 2.0 +
                       blow->dice.m_bonus;
      int max_hit = blow->dice.base + blow->dice.dice * blow->dice.sides +
                    blow->dice.m_bonus;
      if (avg_hit < 0)
        avg_hit = 0;
      if (max_hit < 0)
        max_hit = 0;

      file_putf(fo, ", avgDamagePerHit: %.2f, maxDamagePerHit: %d", avg_hit,
                max_hit);
    } else {
      file_put(fo, ", avgDamagePerHit: null, maxDamagePerHit: null");
    }

    file_putf(fo, ", timesSeen: %d }", blow->times_seen);
    first_blow = false;
  }
  file_put(fo, "]");
  if (has_turn_damage) {
    file_putf(fo,
              ", meleeDamagePerPlayerTurn: { average: %.2f, max: %d, "
              "averageActions: %.2f, maxActions: %d }",
              avg_turn_damage, max_turn_damage, avg_actions, max_actions);
  }
  write_max_special_damage(fo, mon, lore);
}

static int find_slot_by_name(const struct player *p, const char *name) {
  int i;

  if (!p || !name || !p->body.slots)
    return -1;

  for (i = 0; i < p->body.count; i++) {
    if (p->body.slots[i].name && streq(p->body.slots[i].name, name))
      return i;
  }
  return -1;
}

static bool calc_bonuses_for_swap(const struct player_shape *shape,
                                  int swap_slot,
                                  const struct object *swap_obj,
                                  bool replace_slot,
                                  struct player_state *state_out) {
  struct player sim_player;
  struct player_upkeep sim_upkeep;
  struct equip_slot *sim_slots;
  struct object sim_obj;

  if (!player || !state_out || !player->body.slots || player->body.count <= 0)
    return false;

  sim_player = *player;
  if (player->upkeep) {
    sim_upkeep = *player->upkeep;
    sim_player.upkeep = &sim_upkeep;
  }

  sim_slots = mem_zalloc((size_t)player->body.count * sizeof(*sim_slots));
  memcpy(sim_slots, player->body.slots,
         (size_t)player->body.count * sizeof(*sim_slots));
  sim_player.body.slots = sim_slots;

  if (shape)
    sim_player.shape = (struct player_shape *)shape;

  if (replace_slot && swap_slot >= 0 && swap_slot < sim_player.body.count) {
    if (swap_obj) {
      sim_obj = *swap_obj;
      sim_obj.number = 1;
      sim_slots[swap_slot].obj = &sim_obj;
    } else {
      sim_slots[swap_slot].obj = NULL;
    }
  }

  state_out->stat_ind[STAT_STR] = 0;
  state_out->stat_ind[STAT_DEX] = 0;
  calc_bonuses(&sim_player, state_out, true, false);

  mem_free(sim_slots);
  return true;
}

static int weapon_blows_centiblows(const struct object *weapon) {
  int weapon_slot = find_slot_by_name(player, "weapon");
  struct player_state local_state;

  if (!weapon || weapon_slot < 0)
    return 0;

  if (!calc_bonuses_for_swap(NULL, weapon_slot, weapon, true, &local_state))
    return 0;

  return local_state.num_blows;
}

static void write_weapon_eval(ang_file *fo, const struct object *weapon,
                              const struct monster *top_threat) {
  int normal_damage = -1;
  int *brand_damage;
  int *slay_damage;
  bool nonweap_slay = false;
  bool has_average_damage = false;
  int blows_centiblows = 0;
  int to_hit_base;
  const struct monster_lore *top_lore;

  if (!weapon)
    return;

  /* Don't leak damage for unidentified items */
  if (!object_fully_known(weapon))
    return;

  brand_damage = mem_zalloc(z_info->brand_max * sizeof(*brand_damage));
  slay_damage = mem_zalloc(z_info->slay_max * sizeof(*slay_damage));

  if (weapon->known && weapon->known->dd > 0 && weapon->known->ds > 0) {
    (void)obj_known_damage(weapon, &normal_damage, brand_damage, slay_damage,
                           &nonweap_slay, false);
    has_average_damage = (normal_damage >= 0);
  }

  blows_centiblows = weapon_blows_centiblows(weapon);
  to_hit_base = chance_of_melee_hit_base(player, weapon);

  file_put(fo, ", weaponEval: { ");
  if (has_average_damage) {
    file_putf(fo, "avgDamagePerRound: %.1f", normal_damage / 10.0);
  } else {
    file_put(fo, "avgDamagePerRound: null");
  }

  file_putf(fo, ", blowsPerRound: %.2f", blows_centiblows / 100.0);

  if (has_average_damage && blows_centiblows > 0) {
    double avg_per_hit = (normal_damage * 10.0) / blows_centiblows;
    file_putf(fo, ", avgDamagePerHit: %.2f", avg_per_hit);
  } else {
    file_put(fo, ", avgDamagePerHit: null");
  }

  file_putf(fo, ", toHitBase: %d", to_hit_base);

  top_lore = (top_threat && top_threat->race) ? get_lore(top_threat->race) : NULL;
  if (top_threat && top_threat->race && monster_ac_known(top_lore)) {
    random_chance hit;
    int pct;
    double avg_vs_top = 0.0;

    hit_chance(&hit, to_hit_base, top_threat->race->ac);
    pct = random_chance_scaled(hit, 100);
    if (has_average_damage)
      avg_vs_top = (normal_damage / 10.0) * (pct / 100.0);
    file_putf(fo, ", avgDamagePerRoundVsTopThreat: %.2f", avg_vs_top);
    file_putf(fo, ", topThreatAC: %d", top_threat->race->ac);
  } else {
    file_put(fo, ", avgDamagePerRoundVsTopThreat: null");
  }

  file_put(fo, " }");

  mem_free(slay_damage);
  mem_free(brand_damage);
}

static int max_circle_squares(int radius) {
  int dy, dx;
  int n = 0;

  if (radius <= 0)
    return 1;

  for (dy = -radius; dy <= radius; dy++) {
    for (dx = -radius; dx <= radius; dx++) {
      if (dx * dx + dy * dy <= radius * radius)
        n++;
    }
  }

  return n;
}

static int estimate_max_aoe_squares(const struct effect *effect,
                                    const char *shape) {
  int default_line_range =
      (z_info && z_info->max_range > 0) ? z_info->max_range : 1;

  if (!effect || !shape)
    return 1;

  if (streq(shape, "ball"))
    return max_circle_squares(MAX(1, effect->radius));

  if (streq(shape, "cone")) {
    int range = MAX(1, effect->y);
    int arc = effect->other > 0 ? effect->other : 60;
    int full = max_circle_squares(range);
    return MAX(1, (full * arc + 359) / 360);
  }

  if (streq(shape, "beam") || streq(shape, "lineOfSight") ||
      streq(shape, "bolt"))
    return MAX(1, effect->y > 0 ? effect->y : default_line_range);

  if (streq(shape, "adjacentArea"))
    return 8;

  return 1;
}

struct attack_action_summary {
  char name[128];
  double expected_damage;
  double min_damage;
  double fail_pct;
  bool fail_is_miss;
  bool fail_unknown;
  bool ttk_unknown;
  bool is_form_change;
  const struct player_shape *form_shape;
  const struct object *form_weapon;
  bool form_weapon_requires_wield;
  double form_miss_pct;
  double time_to_kill;
  int sp_cost;
  double expected_damage_per_sp;
};

/* Estimate the random resistance used by project-mon.c. */
static void reduce_random_resistance(double *avg, double *min, int factor) {
  int divisor;
  double sum = 0.0;

  for (divisor = 7; divisor <= 12; divisor++)
    sum += (int)(*avg * factor / divisor);
  *avg = sum / 6.0;
  *min = (int)(*min * factor / 12);
}

static void adjust_projection_damage(const struct monster *target, int type,
                                     double *avg, double *min) {
  const struct monster_lore *lore;
  bitflag known_flags[RF_SIZE];
  bitflag known_spells[RSF_SIZE];
  int immune = RF_NONE, hurt = RF_NONE, breath = RSF_NONE, factor = 3;

  if (!target || !target->race)
    return;

  lore = get_lore(target->race);
  if (!lore)
    return;

  get_known_monster_flags(target->race, lore, known_flags);
  get_known_monster_spell_flags(target->race, lore, known_spells);

  switch (type) {
  case PROJ_ACID: immune = RF_IM_ACID; break;
  case PROJ_ELEC: immune = RF_IM_ELEC; break;
  case PROJ_FIRE: immune = RF_IM_FIRE; hurt = RF_HURT_FIRE; break;
  case PROJ_COLD:
  case PROJ_ICE: immune = RF_IM_COLD; hurt = RF_HURT_COLD; break;
  case PROJ_POIS: immune = RF_IM_POIS; break;
  case PROJ_LIGHT:
    if (rsf_has(known_spells, RSF_BR_LIGHT)) {
      reduce_random_resistance(avg, min, 2);
    } else if (rf_has(known_flags, RF_HURT_LIGHT)) {
      *avg *= 2; *min *= 2;
    }
    return;
  case PROJ_LIGHT_WEAK:
    if (!rf_has(known_flags, RF_HURT_LIGHT)) *avg = *min = 0;
    return;
  case PROJ_DARK_WEAK:
    *avg = *min = 0;
    return;
  case PROJ_KILL_WALL:
    if (!rf_has(known_flags, RF_HURT_ROCK)) *avg = *min = 0;
    return;
  case PROJ_MON_DRAIN:
    if (rf_has(known_flags, RF_UNDEAD) || rf_has(known_flags, RF_DEMON) ||
        rf_has(known_flags, RF_NONLIVING)) {
      *avg = *min = 0;
    }
    return;
  case PROJ_NETHER:
    if (rf_has(known_flags, RF_UNDEAD)) {
      *avg = *min = 0;
    } else if (rf_has(known_flags, RF_IM_NETHER)) {
      reduce_random_resistance(avg, min, 3);
    } else if (rf_has(known_flags, RF_EVIL)) {
      *avg = (int)(*avg / 2); *min = (int)(*min / 2);
    }
    return;
  case PROJ_WATER:
    if (rf_has(known_flags, RF_IM_WATER)) *avg = *min = 0;
    return;
  case PROJ_HOLY_ORB:
    if (rf_has(known_flags, RF_EVIL)) { *avg *= 2; *min *= 2; }
    return;
  case PROJ_NEXUS: immune = RF_IM_NEXUS; break;
  case PROJ_DISEN: immune = RF_IM_DISEN; break;
  case PROJ_PLASMA: immune = RF_IM_PLASMA; break;
  case PROJ_DARK: breath = RSF_BR_DARK; factor = 2; break;
  case PROJ_SOUND: breath = RSF_BR_SOUN; factor = 2; break;
  case PROJ_SHARD: breath = RSF_BR_SHAR; break;
  case PROJ_CHAOS: breath = RSF_BR_CHAO; break;
  case PROJ_GRAVITY: breath = RSF_BR_GRAV; break;
  case PROJ_INERTIA: breath = RSF_BR_INER; break;
  case PROJ_FORCE: breath = RSF_BR_WALL; break;
  case PROJ_TIME: breath = RSF_BR_TIME; break;
  case PROJ_DISP_UNDEAD:
    if (!rf_has(known_flags, RF_UNDEAD)) *avg = *min = 0;
    return;
  case PROJ_DISP_EVIL:
    if (!rf_has(known_flags, RF_EVIL)) *avg = *min = 0;
    return;
  default: return;
  }

  if (breath != RSF_NONE) {
    if (rsf_has(known_spells, breath))
      reduce_random_resistance(avg, min, factor);
  } else if (immune != RF_NONE && rf_has(known_flags, immune)) {
    if (type == PROJ_NEXUS || type == PROJ_DISEN || type == PROJ_PLASMA) {
      reduce_random_resistance(avg, min, 3);
    } else {
      *avg = (int)(*avg / 9); *min = (int)(*min / 9);
    }
  } else if (hurt != RF_NONE && rf_has(known_flags, hurt)) {
    *avg *= 2; *min *= 2;
  }
}

static bool is_projection_effect(int index) {
  switch (index) {
  case EF_SPOT: case EF_SPHERE: case EF_BALL: case EF_BREATH:
  case EF_ARC: case EF_SHORT_BEAM: case EF_SWARM: case EF_STRIKE:
  case EF_STAR: case EF_STAR_BALL: case EF_BOLT: case EF_BEAM:
  case EF_BOLT_OR_BEAM: case EF_LINE: case EF_BOLT_STATUS_DAM:
  case EF_PROJECT_LOS: case EF_PROJECT_LOS_AWARE:
    return true;
  default:
    return false;
  }
}

/* Crush damages only on rolls strictly greater than the target's HP. */
static void estimate_crush_damage(const dice_t *dice, int boost, int hp,
                                  double *avg, double *min) {
  random_value value;
  int min_roll, max_roll;
  size_t sum, limit;
  double *previous, *current;
  int die;
  bool can_fail = false;

  dice_random_value(dice, &value);
  min_roll = value.base + value.dice;
  max_roll = value.base + value.dice * value.sides;
  min_roll = min_roll * (100 + boost) / 100;
  max_roll = max_roll * (100 + boost) / 100;
  if (hp >= max_roll) {
    *avg = *min = 0;
    return;
  }
  if (hp < min_roll)
    return;

  limit = (size_t)value.dice * value.sides;
  previous = mem_zalloc((limit + 1) * sizeof(*previous));
  current = mem_zalloc((limit + 1) * sizeof(*current));
  previous[0] = 1.0;
  for (die = 1; die <= value.dice; die++) {
    double window = 0.0;
    double *swap;
    for (sum = 1; sum <= (size_t)die * value.sides; sum++) {
      window += previous[sum - 1];
      if (sum > (size_t)value.sides)
        window -= previous[sum - value.sides - 1];
      current[sum] = window / value.sides;
    }
    swap = previous;
    previous = current;
    current = swap;
    memset(current, 0, (limit + 1) * sizeof(*current));
  }
  *avg = 0;
  *min = 0;
  for (sum = value.dice; sum <= limit; sum++) {
    int damage = (value.base + (int)sum) * (100 + boost) / 100;
    if (damage > hp) {
      *avg += previous[sum] * damage;
      if (!can_fail && (*min == 0 || damage < *min))
        *min = damage;
    } else {
      can_fail = true;
      *min = 0;
    }
  }
  mem_free(current);
  mem_free(previous);
}

static void estimate_effect_damage(const struct effect *effect,
                                   const dice_t *shared_dice,
                                   const struct monster *target, int boost,
                                   double *avg, double *min) {
  double scale;
  const struct monster_lore *lore = NULL;
  bitflag known_flags[RF_SIZE];

  *avg = *min = 0;
  if (effect->index == EF_RANDOM || effect->index == EF_SELECT) {
    const struct effect *child = effect->next;
    int n = dice_evaluate(shared_dice ? shared_dice : effect->dice, 0,
                          AVERAGE, NULL);
    int i;
    double lowest = -1;

    for (i = 0; child && i < n; i++, child = child->next) {
      double child_avg, child_min;
      estimate_effect_damage(child, shared_dice, target, boost,
                             &child_avg, &child_min);
      *avg += child_avg;
      if (lowest < 0 || child_min < lowest) lowest = child_min;
    }
    if (i) {
      *avg /= i;
      *min = lowest;
    }
    return;
  }
  if (!spell_effect_damages(effect))
    return;

  if (target && target->race) {
    lore = get_lore(target->race);
    get_known_monster_flags(target->race, lore, known_flags);

    /* Rankings assume a suitable position, but still respect known target type. */
    if ((effect->index == EF_TAP_UNLIFE &&
         !rf_has(known_flags, RF_UNDEAD)) ||
        (effect->index == EF_JUMP_AND_BITE &&
         (rf_has(known_flags, RF_UNDEAD) ||
          rf_has(known_flags, RF_DEMON) ||
          rf_has(known_flags, RF_NONLIVING)))) {
      return;
    }
  }

  switch (effect->index) {
  case EF_SPOT: case EF_SPHERE: case EF_BREATH: case EF_SHORT_BEAM:
  case EF_TAP_UNLIFE: case EF_CURSE: case EF_JUMP_AND_BITE:
    scale = 1.0;
    break;
  case EF_PROJECT_LOS: case EF_PROJECT_LOS_AWARE:
    scale = effect->other && !shared_dice ? (100 + boost) / 100.0 : 1.0;
    break;
  default:
    scale = (100 + boost) / 100.0;
  }
  *avg = spell_effect_avg_damage(effect, shared_dice) * scale;
  *min = effect_min_damage(effect, shared_dice) * scale;
  if (target && (effect->index == EF_PROJECT_LOS ||
                 effect->index == EF_PROJECT_LOS_AWARE) &&
      effect->subtype == PROJ_MON_CRUSH && monster_hp_known(lore)) {
    int est_hp = (int)known_monster_hp_estimate(target, lore, AVERAGE);
    estimate_crush_damage(shared_dice ? shared_dice : effect->dice,
                          effect->other && !shared_dice ? boost : 0,
                          est_hp, avg, min);
  }
  if (is_projection_effect(effect->index))
    adjust_projection_damage(target, effect->subtype, avg, min);
}

static int top_threat_hit_percent(int to_hit,
                                  const struct monster *top_threat) {
  const struct monster_lore *lore;
  random_chance hit;

  if (!top_threat || !top_threat->race)
    return 100;

  lore = get_lore(top_threat->race);
  if (!monster_ac_known(lore))
    return 100;

  hit_chance(&hit, to_hit, top_threat->race->ac);
  return random_chance_scaled(hit, 100);
}

/* The expected damage is reduced by the failure (or miss) chance; the minimum
 * damage is not. */
static void add_attack_action(struct attack_action_summary *actions, int *count,
                              int max_count, const char *name,
                              double avg_damage, double min_damage,
                              double fail_pct, bool fail_is_miss) {
  if (!actions || !count || !name || *count >= max_count)
    return;

  my_strcpy(actions[*count].name, name, sizeof(actions[*count].name));
  actions[*count].expected_damage = avg_damage * (100.0 - fail_pct) / 100.0;
  actions[*count].min_damage = min_damage;
  actions[*count].fail_pct = fail_pct;
  actions[*count].fail_is_miss = fail_is_miss;
  actions[*count].fail_unknown = false;
  actions[*count].ttk_unknown = false;
  actions[*count].is_form_change = false;
  actions[*count].form_shape = NULL;
  actions[*count].form_weapon = NULL;
  actions[*count].form_weapon_requires_wield = false;
  actions[*count].form_miss_pct = 0.0;
  actions[*count].time_to_kill = 0.0;
  actions[*count].sp_cost = 0;
  actions[*count].expected_damage_per_sp = 0.0;
  (*count)++;
}

static const struct player_shape *shape_by_index(int sidx) {
  const struct player_shape *shape;

  for (shape = shapes; shape; shape = shape->next) {
    if (shape->sidx == sidx)
      return shape;
  }
  return NULL;
}

static void add_form_change_action(struct attack_action_summary *actions,
                                   int *count, int max_count,
                                   const char *name, double fail_pct,
                                   int sp_cost, double avg_damage,
                                   double min_damage, double miss_pct,
                                   const struct object *weapon,
                                   bool requires_wield,
                                   const struct player_shape *shape) {
  int old_count;

  if (!shape)
    return;

  (void)fail_pct;
  old_count = *count;
  add_attack_action(actions, count, max_count, name,
                    avg_damage * (100.0 - miss_pct) / 100.0, min_damage,
                    miss_pct, true);
  if (*count == old_count)
    return;

  actions[*count - 1].is_form_change = true;
  actions[*count - 1].form_shape = shape;
  actions[*count - 1].form_weapon = weapon;
  actions[*count - 1].form_weapon_requires_wield = requires_wield;
  actions[*count - 1].form_miss_pct = miss_pct;
  actions[*count - 1].sp_cost = sp_cost;
}

static int object_device_level(const struct object *obj) {
  if (obj->artifact)
    return obj->artifact->level;
  if (obj->activation)
    return obj->activation->level;
  return obj->kind->level;
}

/* Sums the damage of a chain of effects against the target. */
bool charoutput_effect_damage(struct effect *chain,
                              const struct monster *target, int boost,
                              double *avg_total, double *min_total) {
  struct effect *effect;
  const dice_t *shared_dice = NULL;
  bool has_damage = false;

  *avg_total = 0.0;
  *min_total = 0.0;

  for (effect = chain; effect; effect = effect_next(effect)) {
    double avg, min;

    if (effect->index == EF_SET_VALUE) {
      shared_dice = effect->dice;
      continue;
    }
    if (effect->index == EF_CLEAR_VALUE) {
      shared_dice = NULL;
      continue;
    }
    if (!spell_effect_damages(effect))
      continue;

    estimate_effect_damage(effect, shared_dice, target, boost, &avg, &min);
    *avg_total += avg;
    *min_total += min;
    has_damage = true;
  }

  return has_damage && (*avg_total > 0.0 || *min_total > 0.0);
}

/* Returns the extra multiplier the best brand or slay of the given objects
 * (and, in melee, of the other equipment and temporary effects) gives against
 * the target, or 0 if none applies.  Only known brands, slays, and monster
 * flags count. */
static int target_brand_slay_mult(const struct monster *target,
                                  const struct object *obj1,
                                  const struct object *obj2, bool melee,
                                  int *brand_out, int *slay_out) {
  const struct monster_lore *lore;
  struct monster_race known_race;
  struct monster known_mon;
  bitflag known_flags[RF_SIZE];
  bitflag known_spells[RSF_SIZE];
  int b = 0;
  int s = 0;
  char verb[20];

  *brand_out = 0;
  *slay_out = 0;
  if (!target || !target->race)
    return 0;

  lore = get_lore(target->race);
  if (!lore)
    return 0;

  known_race = *target->race;
  get_known_monster_flags(target->race, lore, known_flags);
  get_known_monster_spell_flags(target->race, lore, known_spells);
  rf_copy(known_race.flags, known_flags);
  rsf_copy(known_race.spell_flags, known_spells);

  known_mon = *target;
  known_mon.race = &known_race;

  if (melee) {
    int j;

    for (j = 2; j < player->body.count; j++) {
      struct object *slot_obj = slot_object(player, j);

      if (slot_obj && slot_obj->known)
        improve_attack_modifier(player, slot_obj->known, &known_mon, &b, &s,
                                verb, false);
    }
  }
  if (obj1 && obj1->known)
    improve_attack_modifier(player, obj1->known, &known_mon, &b, &s, verb,
                            !melee);
  if (obj2 && obj2->known)
    improve_attack_modifier(player, obj2->known, &known_mon, &b, &s, verb,
                            !melee);
  if (melee)
    improve_attack_modifier(player, NULL, &known_mon, &b, &s, verb, false);

  *brand_out = b;
  *slay_out = s;
  if (s)
    return slays[s].multiplier;
  if (b)
    return get_monster_brand_multiplier(&known_mon, &brands[b], false);
  return 0;
}

static bool estimate_form_attack(const struct player_shape *shape,
                                 const struct object *weapon,
                                 const struct monster *target,
                                 double *avg_damage, double *min_damage,
                                 double *miss_pct) {
  int weapon_slot = find_slot_by_name(player, "weapon");
  struct player_state form_state;
  int blows_centiblows;
  int hit_pct;

  if (!shape || weapon_slot < 0 ||
      (weapon && (!weapon->known || weapon->known->dd <= 0 ||
                  weapon->known->ds <= 0))) {
    return false;
  }

  if (!calc_bonuses_for_swap(shape, weapon_slot, weapon, true, &form_state))
    return false;

  blows_centiblows = form_state.num_blows;
  if (blows_centiblows <= 0)
    return false;

  hit_pct = top_threat_hit_percent(
      form_state.skills[SKILL_TO_HIT_MELEE] +
          (weapon ? object_to_hit(weapon) : 0) * BTH_PLUS_ADJ,
      target);
  *miss_pct = 100.0 - hit_pct;

  if (weapon) {
    int b, s;
    int mult = target_brand_slay_mult(target, weapon, NULL, true, &b, &s);
    double avg_per_hit;
    int min_per_hit;

    if (mult < 1)
      mult = 1;

    avg_per_hit = weapon->known->dd * (weapon->known->ds + 1) / 2.0 * mult +
                  object_to_dam(weapon->known) + form_state.to_d;
    min_per_hit = weapon->known->dd * mult + object_to_dam(weapon->known) +
                  form_state.to_d;
    if (avg_per_hit < 0.0)
      avg_per_hit = 0.0;
    if (min_per_hit < 0)
      min_per_hit = 0;

    *avg_damage = (blows_centiblows / 100.0) * avg_per_hit;
    *min_damage = (blows_centiblows / 100.0) * min_per_hit;
  } else {
    int b, s;
    int mult = target_brand_slay_mult(target, NULL, NULL, true, &b, &s);
    int damage_per_hit;

    if (mult < 1)
      mult = 1;
    damage_per_hit = MAX(0, mult + form_state.to_d);
    *avg_damage = *min_damage = (blows_centiblows / 100.0) * damage_per_hit;
  }

  return true;
}

static void add_form_change_actions(struct attack_action_summary *actions,
                                    int *count, int max_count,
                                    const char *name, double fail_pct,
                                    int sp_cost,
                                    const struct player_shape *shape,
                                    const struct monster *target) {
  const struct object *weapon =
      equipped_item_by_slot_name(player, "weapon");
  const struct object *best_inventory_weapon = NULL;
  double equipped_avg, equipped_min, equipped_miss;
  double equipped_expected = -1.0;
  double best_expected = -1.0;
  double best_avg = 0.0, best_min = 0.0, best_miss = 0.0;
  const struct object *obj;

  if (!shape)
    return;

  if (estimate_form_attack(shape, weapon, target, &equipped_avg,
                           &equipped_min, &equipped_miss)) {
    equipped_expected = equipped_avg * (100.0 - equipped_miss) / 100.0;
    add_form_change_action(actions, count, max_count, name, fail_pct, sp_cost,
                           equipped_avg, equipped_min, equipped_miss, weapon,
                           false, shape);
  }

  for (obj = player->gear; obj; obj = obj->next) {
    double avg, min, miss, expected;

    if (!tval_is_melee_weapon(obj) || obj == weapon ||
        object_is_equipped(player->body, obj)) {
      continue;
    }
    if (!estimate_form_attack(shape, obj, target, &avg, &min, &miss))
      continue;

    expected = avg * (100.0 - miss) / 100.0;
    if (expected > best_expected) {
      best_inventory_weapon = obj;
      best_expected = expected;
      best_avg = avg;
      best_min = min;
      best_miss = miss;
    }
  }

  if (best_inventory_weapon && best_expected > equipped_expected) {
    add_form_change_action(actions, count, max_count, name, fail_pct, sp_cost,
                           best_avg, best_min, best_miss,
                           best_inventory_weapon, true, shape);
  }
}

static void collect_attack_actions(struct attack_action_summary *actions,
                                   int *action_count, int max_count,
                                   const struct monster *target) {
  const struct object *obj;
  const struct monster_lore *target_lore = NULL;
  bool ac_known = false;
  bool hp_known = false;
  double est_target_hp = 0.0;

  if (!actions || !action_count)
    return;

  *action_count = 0;

  if (target && target->race) {
    target_lore = get_lore(target->race);
    ac_known = monster_ac_known(target_lore);
    hp_known = monster_hp_known(target_lore);
    if (hp_known)
      est_target_hp = known_monster_hp_estimate(target, target_lore, AVERAGE);
  }

  for (obj = player->gear; obj; obj = obj->next) {
    if (tval_is_melee_weapon(obj)) {
      int normal_damage = -1;
      int *brand_damage = mem_zalloc(z_info->brand_max * sizeof(*brand_damage));
      int *slay_damage = mem_zalloc(z_info->slay_max * sizeof(*slay_damage));
      bool nonweap_slay = false;

      /* Don't include unidentified items in attack actions */
      if (!object_fully_known(obj)) {
        mem_free(slay_damage);
        mem_free(brand_damage);
        continue;
      }

      (void)obj_known_damage(obj, &normal_damage, brand_damage, slay_damage,
                             &nonweap_slay, false);

      if (obj->known && obj->known->dd > 0 && obj->known->ds > 0 &&
          normal_damage >= 0) {
        int to_hit = chance_of_melee_hit_base(player, obj);
        int hit_pct = top_threat_hit_percent(to_hit, target);
        int blows_centiblows = weapon_blows_centiblows(obj);
        int b, s;
        int mult = target_brand_slay_mult(target, obj, NULL, true, &b, &s);
        int min_per_hit;
        double min_per_round;
        double expected = normal_damage / 10.0;
        char action_name[180];

        if (mult > 1) {
          int base_mult = s ? slays[s].multiplier : brands[b].multiplier;
          int tenths = s ? slay_damage[s] : brand_damage[b];

          /* Vulnerability doubles the brand's extra damage. */
          if (tenths > normal_damage && base_mult > 1) {
            expected = (normal_damage + (double)(tenths - normal_damage) *
                                            (mult - 1) / (base_mult - 1)) /
                       10.0;
          }
        } else {
          mult = 1;
        }

        min_per_hit = obj->known->dd * mult + object_to_dam(obj->known) +
                      player->state.to_d;
        if (min_per_hit < 0)
          min_per_hit = 0;
        min_per_round = (blows_centiblows / 100.0) * min_per_hit;
        object_desc(action_name, sizeof(action_name), obj,
                    ODESC_PREFIX | ODESC_FULL, player);
        if (normal_damage >= 0 && blows_centiblows > 0 && min_per_hit > 0) {
          add_attack_action(actions, action_count, max_count, action_name,
                            expected, min_per_round, 100 - hit_pct, true);
        }
      }

      mem_free(slay_damage);
      mem_free(brand_damage);
    }

    if (tval_is_ammo(obj)) {
      const struct object *best_launcher = NULL;
      struct player_state best_state;
      int best_to_hit = 0;
      double best_min_shot = 0.0;
      double best_avg_round_vs_target = -1.0;
      double best_avg_round_raw = 0.0;
      const struct object *launch;
      int ammo_dd =
          (obj->known && obj->known->dd > 0) ? obj->known->dd : obj->dd;
      int ammo_ds =
          (obj->known && obj->known->ds > 0) ? obj->known->ds : obj->ds;

      /* Don't include unidentified ammo in attack actions */
      if (!object_fully_known(obj))
        continue;

      if (ammo_dd > 0 && ammo_ds > 0) {
        for (launch = player->gear; launch; launch = launch->next) {
          struct player_state local_state;
          int to_hit;
          int hit_pct;
          double avg_shot;
          double avg_round_vs_target;
          double min_shot;

          int b, s;
          int extra;
          double factor;

          if (!tval_is_launcher(launch))
            continue;
          if (!launcher_matches_ammo(launch, obj->tval))
            continue;
          if (!compute_launcher_state(launch, &local_state))
            continue;
          extra = target_brand_slay_mult(target, obj, launch, false, &b, &s);
          factor = (MAX(1, local_state.ammo_mult) + extra) /
                   (double)MAX(1, local_state.ammo_mult);

          to_hit =
              local_state.skills[SKILL_TO_HIT_BOW] +
              (object_to_hit(obj) + local_state.to_h + object_to_hit(launch)) *
                  BTH_PLUS_ADJ;
          hit_pct = top_threat_hit_percent(to_hit, target);

          avg_shot = ammo_dd * (ammo_ds + 1) / 2.0 + object_to_dam(obj) +
                     object_to_dam(launch);
          min_shot = ammo_dd + object_to_dam(obj) + object_to_dam(launch);
          avg_shot *= MAX(1, local_state.ammo_mult) * factor;
          min_shot *= MAX(1, local_state.ammo_mult) * factor;
          if (avg_shot < 0)
            avg_shot = 0;
          if (min_shot < 0)
            min_shot = 0;

          avg_round_vs_target =
              avg_shot * (local_state.num_shots / 10.0) * (hit_pct / 100.0);
          if (avg_round_vs_target > best_avg_round_vs_target) {
            best_avg_round_vs_target = avg_round_vs_target;
            best_avg_round_raw = avg_shot * (local_state.num_shots / 10.0);
            best_launcher = launch;
            best_state = local_state;
            best_to_hit = to_hit;
            best_min_shot = min_shot;
          }
        }

        if (best_launcher) {
          int hit_pct = top_threat_hit_percent(best_to_hit, target);
          double min_round =
              best_min_shot * (best_state.num_shots / 10.0);
          char ammo_name[180];
          char launcher_name[180];
          char action_name[300];

          object_desc(ammo_name, sizeof(ammo_name), obj,
                      ODESC_PREFIX | ODESC_FULL, player);
          object_desc(launcher_name, sizeof(launcher_name), best_launcher,
                      ODESC_PREFIX | ODESC_FULL, player);
          strnfmt(action_name, sizeof(action_name), "%s with %s", ammo_name,
                  launcher_name);

          if (best_avg_round_vs_target > 0.0 || min_round > 0.0) {
            add_attack_action(actions, action_count, max_count, action_name,
                              best_avg_round_raw, min_round, 100 - hit_pct,
                              true);
          }
        }
      }
    }

    /* Include all throwing items (throwing weapons, shots, flasks of oil) */
    if (of_has(obj->flags, OF_THROWING) && object_fully_known(obj)) {
      int obj_dd =
          (obj->known && obj->known->dd > 0) ? obj->known->dd : obj->dd;
      int obj_ds =
          (obj->known && obj->known->ds > 0) ? obj->known->ds : obj->ds;

      if (obj_dd > 0 && obj_ds > 0) {
        int to_hit = player->state.skills[SKILL_TO_HIT_THROW] +
                      (object_to_hit(obj) + player->state.to_h) * BTH_PLUS_ADJ;
        int hit_pct = top_threat_hit_percent(to_hit, target);
        int weight = object_weight_one(obj);
        int throw_mult = 2 + weight / 12;
        int b, s;
        int mult = target_brand_slay_mult(target, obj, NULL, false, &b, &s);
        int normal_damage = -1;
        int *brand_damage = mem_zalloc(z_info->brand_max * sizeof(*brand_damage));
        int *slay_damage = mem_zalloc(z_info->slay_max * sizeof(*slay_damage));
        bool nonweap_slay = false;
        double avg_throw = 0.0;
        double min_throw = 0.0;
        char item_name[180];
        char action_name[200];

        (void)obj_known_damage(obj, &normal_damage, brand_damage, slay_damage,
                                &nonweap_slay, true);

        if (normal_damage >= 0) {
          avg_throw = normal_damage / 10.0;
          if (mult > 0) {
            int base_mult = s ? slays[s].multiplier : brands[b].multiplier;
            int tenths = s ? slay_damage[s] : brand_damage[b];
            if (tenths > normal_damage && base_mult > 0) {
              avg_throw = (normal_damage + (double)(tenths - normal_damage) *
                                                mult / base_mult) /
                          10.0;
            }
          }
        } else {
          int eff_mult = (mult > 0 ? 1 + mult : 1) * throw_mult;
          avg_throw =
              (obj_dd * (obj_ds + 1) / 2.0 + object_to_dam(obj) +
                player->state.to_d) *
              eff_mult;
        }

        min_throw = (obj_dd + object_to_dam(obj) + player->state.to_d) *
                    ((mult > 0 ? 1 + mult : 1) * throw_mult);
        if (avg_throw < 0.0)
          avg_throw = 0.0;
        if (min_throw < 0.0)
          min_throw = 0.0;

        object_desc(item_name, sizeof(item_name), obj,
                    ODESC_PREFIX | ODESC_FULL, player);

        if (avg_throw > 0.0 || min_throw > 0.0) {
          strnfmt(action_name, sizeof(action_name), "%s (thrown)", item_name);
          add_attack_action(actions, action_count, max_count, action_name,
                            avg_throw, min_throw, 100 - hit_pct, true);
        }

        mem_free(slay_damage);
        mem_free(brand_damage);
      }
    }

    {
      struct effect *chain = object_effect(obj);
      double avg_total;
      double min_total;
      int boost;
      double fail_pct = 0.0;

      if (!chain)
        continue;

      /* Don't include effect damage for unidentified items */
      if (!object_fully_known(obj))
        continue;

      boost = MAX(
          (player->state.skills[SKILL_DEVICE] - object_device_level(obj)) / 2,
          0);
      if (!tval_is_edible(obj) && !tval_is_potion(obj) && !tval_is_scroll(obj))
        fail_pct = get_use_device_chance(obj) / 10.0;

      if (charoutput_effect_damage(chain, target, boost, &avg_total, &min_total)) {
          char item_name[180];
          char action_name[200];

          object_desc(item_name, sizeof(item_name), obj,
                      ODESC_PREFIX | ODESC_FULL, player);
          strnfmt(action_name, sizeof(action_name), "%s (activation)", item_name);
          add_attack_action(actions, action_count, max_count, action_name,
                            avg_total, min_total, fail_pct, false);
        }
      }
  }

  for (obj = player->gear; obj; obj = obj->next) {
    const struct class_book *book = player_object_to_book(player, obj);
    int bi;

    if (!book)
      continue;

    for (bi = 0; bi < book->num_spells; bi++) {
      int sidx = book->spells[bi].sidx;
      const struct class_spell *spell;
      struct effect *effect;
      int fail;
      bool has_damage;
      double avg = 0.0;
      double min = 0.0;
      char action_name[160];

      spell = spell_by_index(player, sidx);
      if (!spell)
        continue;
      if (!(player->spell_flags[sidx] & PY_SPELL_LEARNED))
        continue;
      if (player->spell_flags[sidx] & PY_SPELL_FORGOTTEN)
        continue;

      fail = spell_chance(sidx);
      strnfmt(action_name, sizeof(action_name), "Spell: %s", spell->name);
      for (effect = spell->effect; effect; effect = effect_next(effect)) {
        if (effect->index == EF_SHAPECHANGE) {
          add_form_change_actions(actions, action_count, max_count,
                                  action_name, fail, spell->smana,
                                  shape_by_index(effect->subtype), target);
        }
      }

      has_damage = charoutput_effect_damage(spell->effect, target, 0, &avg, &min);
      if (!has_damage)
        continue;

      add_attack_action(actions, action_count, max_count, action_name, avg, min,
                        fail, false);
      if (*action_count > 0 && spell->smana > 0) {
        actions[*action_count - 1].sp_cost = spell->smana;
        actions[*action_count - 1].expected_damage_per_sp =
            actions[*action_count - 1].expected_damage / spell->smana;
      }
    }
  }

  if (*action_count > 0) {
    int i;
    for (i = 0; i < *action_count; i++) {
      if (target && target->race && actions[i].fail_is_miss && !ac_known)
        actions[i].fail_unknown = true;

      if (actions[i].expected_damage > 0.0 && target && target->race &&
          hp_known && est_target_hp > 0.0) {
        actions[i].time_to_kill = est_target_hp / actions[i].expected_damage;
      } else {
        actions[i].time_to_kill = 0.0;
        if (target && target->race && !hp_known)
          actions[i].ttk_unknown = true;
      }
    }

    for (i = 0; i < *action_count; i++) {
      int j;
      int best = i;
      for (j = i + 1; j < *action_count; j++) {
        if (actions[j].expected_damage > actions[best].expected_damage)
          best = j;
      }
      if (best != i) {
        struct attack_action_summary t = actions[i];
        actions[i] = actions[best];
        actions[best] = t;
      }
    }
  }
}

static void write_best_attack_actions_with_data(ang_file *fo,
                                                const struct attack_action_summary *actions,
                                                int action_count,
                                                const struct monster *top_threat) {
  int damage_action_count = 0;
  int i;

  (void)top_threat;
  file_put(fo, "  bestAttackActions: [");

  if (action_count > 0) {
    int written = 0;
    for (i = 0; i < action_count; i++) {
      int j;

      if (!actions[i].is_form_change && damage_action_count >= 8)
        continue;
      if (written == 0)
        file_put(fo, "\n");
      else
        file_put(fo, ",\n");
      file_put(fo, "    { action: ");
      (void)put_json_string(fo, actions[i].name);

      if (actions[i].is_form_change) {
        char weapon_name[180];

        if (actions[i].form_weapon) {
          object_desc(weapon_name, sizeof(weapon_name),
                      actions[i].form_weapon, ODESC_PREFIX | ODESC_FULL,
                      player);
        } else {
          my_strcpy(weapon_name, "unarmed", sizeof(weapon_name));
        }
        file_put(fo, ", weapon: ");
        (void)put_json_string(fo, weapon_name);
        file_putf(fo, ", expectedDamVsTopThreat: %.2f",
                  actions[i].expected_damage);
        file_putf(fo, ", minDam: %.2f", actions[i].min_damage);
        file_putf(fo, ", failChancePct: %.1f", actions[i].fail_pct);
        if (actions[i].fail_unknown) {
          file_put(fo, ", missChancePct: null");
        } else {
          file_putf(fo, ", missChancePct: %.1f", actions[i].form_miss_pct);
        }
        if (actions[i].ttk_unknown) {
          file_put(fo, ", timeToKill: null");
        } else {
          file_putf(fo, ", timeToKill: %.2f", actions[i].time_to_kill);
        }
      } else {
        file_putf(fo, ", expectedDamVsTopThreat: %.2f",
                  actions[i].expected_damage);
        file_putf(fo, ", minDam: %.2f", actions[i].min_damage);
        if (actions[i].fail_is_miss && actions[i].fail_unknown) {
          file_put(fo, ", missChancePct: null");
        } else {
          file_putf(fo, actions[i].fail_is_miss ? ", missChancePct: %.1f"
                                                : ", failChancePct: %.1f",
                    actions[i].fail_pct);
        }
        if (actions[i].ttk_unknown) {
          file_put(fo, ", timeToKill: null");
        } else {
          file_putf(fo, ", timeToKill: %.2f", actions[i].time_to_kill);
        }
      }
      if (actions[i].sp_cost > 0) {
        file_putf(fo, ", spCost: %d", actions[i].sp_cost);
        file_putf(fo, ", expectedDamPerSp: %.2f",
                  actions[i].expected_damage_per_sp);
      }
      if (actions[i].is_form_change) {
        const struct player_shape *shape = actions[i].form_shape;
        bool first_modifier = true;

        file_put(fo, ", formEffect: { shape: ");
        (void)put_json_string(fo, shape->name);
        file_putf(fo, ", toAC: %d, toHit: %d, toDamage: %d, modifiers: {",
                  shape->to_a, shape->to_h, shape->to_d);
        for (j = 0; j < OBJ_MOD_MAX; j++) {
          const struct obj_property *property;

          if (shape->modifiers[j] == 0)
            continue;
          property = lookup_obj_property(OBJ_PROPERTY_MOD, j);
          if (!first_modifier)
            file_put(fo, ", ");
          (void)put_json_string(fo, property->name);
          file_putf(fo, ": %d", shape->modifiers[j]);
          first_modifier = false;
        }
        file_put(fo, " } }");
      }
      file_put(fo, " }");
      written++;
      if (!actions[i].is_form_change)
        damage_action_count++;
    }
    file_put(fo, "\n");
  }

  file_put(fo, "  ],\n");
}

enum utility_category {
  UTIL_CAT_LIGHT = 0,
  UTIL_CAT_ILLUMINATE,
  UTIL_CAT_DETECT_MONSTERS,
  UTIL_CAT_MAP,
  UTIL_CAT_DETECT_OBJECTS,
  UTIL_CAT_DETECT_TRAPS,
  UTIL_CAT_BUFF_DEBUFF,
  UTIL_CAT_TELEPORT,
  UTIL_CAT_TUNNEL,
  UTIL_CAT_HEAL,
  UTIL_CAT_RECALL,
  UTIL_CAT_FOOD,
  UTIL_CAT_OTHER,
  UTIL_CAT_MAX
};

static const char *const utility_category_names[UTIL_CAT_MAX] = {
  "Light",
  "Illuminate",
  "Detect monsters",
  "Map",
  "Detect objects",
  "Detect traps",
  "Buff/Debuff",
  "Teleport",
  "Tunnel",
  "Heal",
  "Recall",
  "Food",
  "Other"
};

struct utility_action {
  char name[340];
  uint32_t cats;
};

static void format_activation_desc(const struct object *obj, char *buf,
                                   size_t len);

static bool is_beneficial_timed_effect(int tmd) {
  switch (tmd) {
  case TMD_FAST:
  case TMD_PROTEVIL:
  case TMD_INVULN:
  case TMD_HERO:
  case TMD_SHERO:
  case TMD_SHIELD:
  case TMD_BLESSED:
  case TMD_SINVIS:
  case TMD_SINFRA:
  case TMD_OPP_ACID:
  case TMD_OPP_ELEC:
  case TMD_OPP_FIRE:
  case TMD_OPP_COLD:
  case TMD_OPP_POIS:
  case TMD_OPP_CONF:
  case TMD_TELEPATHY:
  case TMD_STONESKIN:
  case TMD_BOLD:
  case TMD_TRAPSAFE:
  case TMD_FASTCAST:
  case TMD_ATT_EVIL:
  case TMD_ATT_DEMON:
  case TMD_ATT_VAMP:
  case TMD_COMMAND:
  case TMD_ATT_RUN:
  case TMD_COVERTRACKS:
  case TMD_STEALTH:
  case TMD_TAUNT:
    return true;
  default:
    return false;
  }
}

enum detect_monster_cap {
  DETECT_CAP_VISIBLE   = (1u << 0),
  DETECT_CAP_INVISIBLE = (1u << 1),
  DETECT_CAP_EVIL      = (1u << 2),
  DETECT_CAP_FEARFUL   = (1u << 3),
  DETECT_CAP_LIVING    = (1u << 4),
  DETECT_CAP_SOUL      = (1u << 5),
  DETECT_CAP_ESP       = (1u << 6)
};

static void classify_effect_node(const struct effect *effect, bool allow_food,
                                 bool in_random, uint32_t *cats,
                                 uint32_t *detect_caps, bool *has_other) {
  if (!effect)
    return;

  if (effect->index == EF_RANDOM || effect->index == EF_SELECT) {
    const struct effect *child = effect->next;
    int n = dice_evaluate(effect->dice, 0, AVERAGE, NULL);
    int i;
    bool child_random = in_random || (effect->index == EF_RANDOM);

    for (i = 0; child && i < n; i++, child = child->next) {
      classify_effect_node(child, allow_food, child_random, cats, detect_caps,
                           has_other);
    }
    return;
  }

  switch (effect->index) {
  case EF_LIGHT_AREA:
    *cats |= (1u << UTIL_CAT_ILLUMINATE);
    break;

  case EF_DARKEN_AREA:
    if (player && pf_has(player->state.pflags, PF_UNLIGHT)) {
      *cats |= (1u << UTIL_CAT_BUFF_DEBUFF);
    } else {
      *has_other = true;
    }
    break;

  case EF_LIGHT_LEVEL:
  case EF_DARKEN_LEVEL:
    *cats |= (1u << UTIL_CAT_ILLUMINATE);
    *cats |= (1u << UTIL_CAT_MAP);
    *cats |= (1u << UTIL_CAT_DETECT_OBJECTS);
    break;

  case EF_MAP_AREA:
    *cats |= (1u << UTIL_CAT_MAP);
    break;

  case EF_DETECT_VISIBLE_MONSTERS:
    *cats |= (1u << UTIL_CAT_DETECT_MONSTERS);
    if (detect_caps && !in_random)
      *detect_caps |= DETECT_CAP_VISIBLE;
    break;

  case EF_DETECT_INVISIBLE_MONSTERS:
    *cats |= (1u << UTIL_CAT_DETECT_MONSTERS);
    if (detect_caps && !in_random)
      *detect_caps |= DETECT_CAP_INVISIBLE;
    break;

  case EF_DETECT_EVIL:
    *cats |= (1u << UTIL_CAT_DETECT_MONSTERS);
    if (detect_caps && !in_random)
      *detect_caps |= DETECT_CAP_EVIL;
    break;

  case EF_DETECT_FEARFUL_MONSTERS:
    *cats |= (1u << UTIL_CAT_DETECT_MONSTERS);
    if (detect_caps && !in_random)
      *detect_caps |= DETECT_CAP_FEARFUL;
    break;

  case EF_DETECT_LIVING_MONSTERS:
    *cats |= (1u << UTIL_CAT_DETECT_MONSTERS);
    if (detect_caps && !in_random)
      *detect_caps |= DETECT_CAP_LIVING;
    break;

  case EF_DETECT_SOUL:
    *cats |= (1u << UTIL_CAT_DETECT_MONSTERS);
    if (detect_caps && !in_random)
      *detect_caps |= DETECT_CAP_SOUL;
    break;

  case EF_READ_MINDS:
    *cats |= (1u << UTIL_CAT_DETECT_MONSTERS);
    *cats |= (1u << UTIL_CAT_MAP);
    break;

  case EF_DETECT_OBJECTS:
  case EF_SENSE_OBJECTS:
  case EF_DETECT_GOLD:
  case EF_SENSE_GOLD:
  case EF_DETECT_ORE:
    *cats |= (1u << UTIL_CAT_DETECT_OBJECTS);
    break;

  case EF_DETECT_TRAPS:
    *cats |= (1u << UTIL_CAT_DETECT_TRAPS);
    break;

  case EF_DETECT_DOORS:
  case EF_DETECT_STAIRS:
    *has_other = true;
    break;

  case EF_TELEPORT:
  case EF_TELEPORT_TO:
  case EF_TELEPORT_LEVEL:
    *cats |= (1u << UTIL_CAT_TELEPORT);
    break;

  case EF_RECALL:
    *cats |= (1u << UTIL_CAT_RECALL);
    break;

  case EF_HEAL_HP:
  case EF_CURE:
  case EF_TIMED_DEC:
  case EF_RESTORE_STAT:
  case EF_RESTORE_EXP:
  case EF_RESTORE_MANA:
  case EF_TAP_UNLIFE:
  case EF_JUMP_AND_BITE:
    *cats |= (1u << UTIL_CAT_HEAL);
    break;

  case EF_NOURISH:
    /* Subtype 1 is DEC_BY; avoid classifying nourishment penalties or small
     * potion side-nourishment as Food. */
    if (allow_food && effect->subtype != 1) {
      *cats |= (1u << UTIL_CAT_FOOD);
    }
    break;

  case EF_TIMED_INC:
  case EF_TIMED_INC_NO_RES:
    if (is_beneficial_timed_effect(effect->subtype)) {
      *cats |= (1u << UTIL_CAT_BUFF_DEBUFF);
    }
    if (effect->subtype == TMD_TELEPATHY) {
      *cats |= (1u << UTIL_CAT_DETECT_MONSTERS);
      if (detect_caps && !in_random)
        *detect_caps |= DETECT_CAP_ESP;
    }
    break;

  case EF_LINE:
  case EF_BOLT:
  case EF_BEAM:
  case EF_BOLT_OR_BEAM:
  case EF_SHORT_BEAM:
    if (effect->subtype == PROJ_LIGHT_WEAK || effect->subtype == PROJ_LIGHT) {
      *cats |= (1u << UTIL_CAT_LIGHT);
    } else if (effect->subtype == PROJ_KILL_WALL) {
      *cats |= (1u << UTIL_CAT_TUNNEL);
    } else if (effect->subtype == PROJ_AWAY_UNDEAD ||
               effect->subtype == PROJ_AWAY_EVIL ||
               effect->subtype == PROJ_AWAY_ALL) {
      *cats |= (1u << UTIL_CAT_TELEPORT);
    } else if (effect->subtype == PROJ_TURN_UNDEAD ||
               effect->subtype == PROJ_TURN_EVIL ||
               effect->subtype == PROJ_TURN_LIVING ||
               effect->subtype == PROJ_TURN_ALL ||
               effect->subtype == PROJ_SLEEP_ALL ||
               effect->subtype == PROJ_MON_POLY ||
               effect->subtype == PROJ_MON_SLOW ||
               effect->subtype == PROJ_MON_CONF ||
               effect->subtype == PROJ_MON_HOLD) {
      *cats |= (1u << UTIL_CAT_BUFF_DEBUFF);
    } else if (effect->subtype == PROJ_KILL_DOOR ||
               effect->subtype == PROJ_KILL_TRAP ||
               effect->subtype == PROJ_MAKE_DOOR ||
               effect->subtype == PROJ_MAKE_TRAP) {
      *has_other = true;
    }
    break;

  case EF_BOLT_STATUS:
  case EF_BOLT_STATUS_DAM:
  case EF_BOLT_AWARE:
  case EF_PROJECT_LOS:
  case EF_PROJECT_LOS_AWARE:
  case EF_BALL:
  case EF_SPHERE:
  case EF_SPOT:
  case EF_TOUCH:
  case EF_TOUCH_AWARE:
    if (effect->subtype == PROJ_KILL_WALL) {
      *cats |= (1u << UTIL_CAT_TUNNEL);
    } else if (effect->subtype == PROJ_AWAY_UNDEAD ||
               effect->subtype == PROJ_AWAY_EVIL ||
               effect->subtype == PROJ_AWAY_ALL) {
      *cats |= (1u << UTIL_CAT_TELEPORT);
    } else if (effect->subtype == PROJ_TURN_UNDEAD ||
               effect->subtype == PROJ_TURN_EVIL ||
               effect->subtype == PROJ_TURN_LIVING ||
               effect->subtype == PROJ_TURN_ALL ||
               effect->subtype == PROJ_SLEEP_ALL ||
               effect->subtype == PROJ_MON_POLY ||
               effect->subtype == PROJ_MON_SLOW ||
               effect->subtype == PROJ_MON_CONF ||
               effect->subtype == PROJ_MON_HOLD) {
      *cats |= (1u << UTIL_CAT_BUFF_DEBUFF);
    } else if (effect->subtype == PROJ_DISEN &&
               (effect->index == EF_BOLT_STATUS ||
                effect->index == EF_BOLT_STATUS_DAM ||
                effect->index == EF_BALL ||
                effect->index == EF_SPOT)) {
      *cats |= (1u << UTIL_CAT_BUFF_DEBUFF);
    } else if (effect->subtype == PROJ_KILL_DOOR ||
               effect->subtype == PROJ_KILL_TRAP ||
               effect->subtype == PROJ_MAKE_DOOR ||
               effect->subtype == PROJ_MAKE_TRAP) {
      *has_other = true;
    }
    break;

  default:
    *has_other = true;
    break;
  }
}

static uint32_t classify_effect_chain(const struct effect *chain,
                                      bool allow_food,
                                      uint32_t *detect_caps) {
  const struct effect *effect;
  uint32_t cats = 0;
  bool has_other = false;

  for (effect = chain; effect;
       effect = effect_next((struct effect *)effect)) {
    classify_effect_node(effect, allow_food, false, &cats, detect_caps,
                         &has_other);
  }

  if (cats == 0 && has_other) {
    cats |= (1u << UTIL_CAT_OTHER);
  }

  return cats;
}

static void add_utility_action(struct utility_action *entries, int *count,
                               int max_count, const char *name,
                               uint32_t cats) {
  if (!entries || !count || !name || !name[0] || cats == 0 ||
      *count >= max_count) {
    return;
  }

  my_strcpy(entries[*count].name, name, sizeof(entries[*count].name));
  entries[*count].cats = cats;
  (*count)++;
}

static bool item_is_flavor_unaware(const struct object *obj) {
  return obj && obj->kind && obj->kind->flavor &&
         !object_flavor_is_aware(obj);
}

static bool item_has_known_tunnel_bonus(const struct object *obj) {
  if (!obj)
    return false;
  if (tval_is_digger(obj))
    return true;
  if (obj->known && obj->known->modifiers[OBJ_MOD_TUNNEL] > 0)
    return true;
  return false;
}

static bool item_has_known_telepathy(const struct object *obj) {
  bitflag known_flags[OF_SIZE];

  if (!obj || !obj->known)
    return false;

  object_flags_known(obj, known_flags);
  return of_has(known_flags, OF_TELEPATHY);
}

static void collect_utility_actions(struct utility_action *entries, int *count,
                                    int max_count, uint32_t *detect_caps) {
  int i;

  if (detect_caps)
    *detect_caps = 0;
  if (!entries || !count)
    return;
  *count = 0;
  if (!player || !player->upkeep)
    return;

  /* Pass 1: Equipped items (passive digging/tunnel gear, ESP, activations) */
  for (i = 0; i < player->body.count && *count < max_count; i++) {
    const struct object *obj = slot_object(player, i);
    char name_buf[320];

    if (!obj)
      continue;

    object_desc(name_buf, sizeof(name_buf), obj, ODESC_PREFIX | ODESC_FULL,
                player);

    if (item_is_flavor_unaware(obj)) {
      add_utility_action(entries, count, max_count, name_buf,
                         (1u << UTIL_CAT_OTHER));
      continue;
    }

    if (item_has_known_tunnel_bonus(obj)) {
      add_utility_action(entries, count, max_count, name_buf,
                         (1u << UTIL_CAT_TUNNEL));
    }

    if (item_has_known_telepathy(obj)) {
      char esp_name[340];

      strnfmt(esp_name, sizeof(esp_name), "%s (ESP)", name_buf);
      add_utility_action(entries, count, max_count, esp_name,
                         (1u << UTIL_CAT_DETECT_MONSTERS));
      if (detect_caps)
        *detect_caps |= DETECT_CAP_ESP;
    }

    if (obj_is_activatable(obj)) {
      char act_name[340];
      uint32_t cats;

      strnfmt(act_name, sizeof(act_name), "%s (activation)", name_buf);
      if (!object_effect_is_known(obj)) {
        cats = (1u << UTIL_CAT_OTHER);
      } else {
        cats = classify_effect_chain(object_effect(obj), false, detect_caps);
      }
      add_utility_action(entries, count, max_count, act_name, cats);
    }
  }

  /* Pass 2: Inventory items */
  for (i = 0; i < z_info->pack_size && *count < max_count; i++) {
    const struct object *obj = player->upkeep->inven[i];
    bool is_consumable_or_device;
    bool has_known_esp;
    bool is_utility_candidate;
    char name_buf[320];
    uint32_t passive_cats = 0;

    if (!obj)
      continue;

    is_consumable_or_device =
        tval_is_scroll(obj) || tval_is_potion(obj) || tval_is_wand(obj) ||
        tval_is_rod(obj) || tval_is_staff(obj) || tval_is_mushroom(obj) ||
        tval_is_food(obj);
    has_known_esp =
        !item_is_flavor_unaware(obj) && item_has_known_telepathy(obj);
    is_utility_candidate = is_consumable_or_device || obj_is_activatable(obj) ||
                           tval_is_jewelry(obj) || tval_is_digger(obj) ||
                           has_known_esp;
    if (!is_utility_candidate)
      continue;

    object_desc(name_buf, sizeof(name_buf), obj, ODESC_PREFIX | ODESC_FULL,
                player);

    /* Unidentified flavored items go straight to Other without leaking their
     * true effects. */
    if (item_is_flavor_unaware(obj)) {
      add_utility_action(entries, count, max_count, name_buf,
                         (1u << UTIL_CAT_OTHER));
      continue;
    }

    if (tval_is_food(obj)) {
      passive_cats |= (1u << UTIL_CAT_FOOD);
    }

    if (item_has_known_tunnel_bonus(obj)) {
      passive_cats |= (1u << UTIL_CAT_TUNNEL);
    }

    if (is_consumable_or_device) {
      struct effect *eff = object_effect(obj);
      if (eff) {
        if (!object_effect_is_known(obj)) {
          passive_cats |= (1u << UTIL_CAT_OTHER);
        } else {
          bool allow_food = !tval_is_potion(obj) && !tval_is_mushroom(obj);
          passive_cats |=
              classify_effect_chain(eff, allow_food, detect_caps);
        }
      }
    }

    if (passive_cats != 0) {
      add_utility_action(entries, count, max_count, name_buf, passive_cats);
    }

    if (has_known_esp) {
      char esp_name[340];

      strnfmt(esp_name, sizeof(esp_name), "%s (ESP)", name_buf);
      add_utility_action(entries, count, max_count, esp_name,
                         (1u << UTIL_CAT_DETECT_MONSTERS));
      if (detect_caps)
        *detect_caps |= DETECT_CAP_ESP;
    }

    if (obj_is_activatable(obj)) {
      char act_name[340];
      uint32_t act_cats;

      strnfmt(act_name, sizeof(act_name), "%s (activation)", name_buf);
      if (!object_effect_is_known(obj)) {
        act_cats = (1u << UTIL_CAT_OTHER);
      } else {
        act_cats =
            classify_effect_chain(object_effect(obj), false, detect_caps);
      }
      add_utility_action(entries, count, max_count, act_name, act_cats);
    }
  }

  /* Pass 3: Learned spells in book order */
  if (player->class && player->class->magic.num_books > 0 &&
      player->class->magic.total_spells > 0) {
    bool *seen = mem_zalloc((size_t)player->class->magic.total_spells *
                            sizeof(*seen));
    int bi, si;

    for (bi = 0; bi < player->class->magic.num_books && *count < max_count;
         bi++) {
      struct class_book *book = &player->class->magic.books[bi];

      if (!book)
        continue;

      for (si = 0; si < book->num_spells && *count < max_count; si++) {
        int sidx = book->spells[si].sidx;
        const struct class_spell *spell;
        uint32_t cats;
        char spell_name[340];

        if (sidx < 0 || sidx >= player->class->magic.total_spells)
          continue;
        if (seen[sidx])
          continue;
        seen[sidx] = true;

        spell = spell_by_index(player, sidx);
        if (!spell)
          continue;
        if (!(player->spell_flags[sidx] & PY_SPELL_LEARNED))
          continue;
        if (player->spell_flags[sidx] & PY_SPELL_FORGOTTEN)
          continue;

        cats = classify_effect_chain(spell->effect, true, detect_caps);
        if (cats != 0) {
          strnfmt(spell_name, sizeof(spell_name), "Spell: %s", spell->name);
          add_utility_action(entries, count, max_count, spell_name, cats);
        }
      }
    }

    mem_free(seen);
  }

  /* Include innate/shape/active ESP if not already provided by an item. */
  if (of_has(player->state.flags, OF_TELEPATHY) &&
      (!detect_caps || !(*detect_caps & DETECT_CAP_ESP))) {
    add_utility_action(entries, count, max_count, "Telepathy (innate/shape)",
                       (1u << UTIL_CAT_DETECT_MONSTERS));
    if (detect_caps)
      *detect_caps |= DETECT_CAP_ESP;
  } else if (player->timed[TMD_TELEPATHY] > 0 &&
             (!detect_caps || !(*detect_caps & DETECT_CAP_ESP))) {
    add_utility_action(entries, count, max_count, "Telepathy (active)",
                       (1u << UTIL_CAT_DETECT_MONSTERS));
    if (detect_caps)
      *detect_caps |= DETECT_CAP_ESP;
  }
}

struct undetected_base_group {
  const struct monster_base *base;
  int total;
  int undetected;
  int weird_only;
  int non_weird;
};

static bool race_is_considered_monster(const struct monster_race *r) {
  if (!r || !r->name || !r->base || !r->base->name)
    return false;
  if (streq(r->base->name, "player"))
    return false;
  if (r->rarity == 0 && !rf_has(r->flags, RF_UNIQUE))
    return false;
  return true;
}

static bool race_is_detected_by_caps(const struct monster_race *race,
                                      uint32_t detect_caps,
                                      bool *esp_weird_only) {
  bool non_esp_detected = false;

  if (esp_weird_only)
    *esp_weird_only = false;

  if (!race)
    return false;

  if ((detect_caps & DETECT_CAP_VISIBLE) && !rf_has(race->flags, RF_INVISIBLE))
    non_esp_detected = true;
  if ((detect_caps & DETECT_CAP_INVISIBLE) && rf_has(race->flags, RF_INVISIBLE))
    non_esp_detected = true;
  if ((detect_caps & DETECT_CAP_EVIL) && rf_has(race->flags, RF_EVIL))
    non_esp_detected = true;
  if ((detect_caps & DETECT_CAP_FEARFUL) && !rf_has(race->flags, RF_NO_FEAR))
    non_esp_detected = true;
  if ((detect_caps & DETECT_CAP_LIVING) &&
      !rf_has(race->flags, RF_UNDEAD) && !rf_has(race->flags, RF_DEMON) &&
      !rf_has(race->flags, RF_NONLIVING)) {
    non_esp_detected = true;
  }
  if ((detect_caps & DETECT_CAP_SOUL) && rf_has(race->flags, RF_SPIRIT))
    non_esp_detected = true;

  if (non_esp_detected)
    return true;

  if (detect_caps & DETECT_CAP_ESP) {
    if (rf_has(race->flags, RF_EMPTY_MIND))
      return false;
    if (rf_has(race->flags, RF_WEIRD_MIND)) {
      if (esp_weird_only)
        *esp_weird_only = true;
      return false;
    }
    return true;
  }

  return false;
}

static void format_monster_base_plural(const char *name, char *buf,
                                       size_t len) {
  size_t n;

  if (!name || !name[0]) {
    my_strcpy(buf, "monsters", len);
    return;
  }

  if (streq(name, "vortex")) {
    my_strcpy(buf, "vortices", len);
  } else if (streq(name, "creeping coins")) {
    my_strcpy(buf, "creeping coins", len);
  } else if (streq(name, "townsfolk")) {
    my_strcpy(buf, "townsfolk", len);
  } else if (streq(name, "person")) {
    my_strcpy(buf, "people", len);
  } else if (streq(name, "ainu")) {
    my_strcpy(buf, "ainur", len);
  } else if (streq(name, "Morgoth")) {
    my_strcpy(buf, "Morgoth", len);
  } else if (streq(name, "icky thing")) {
    my_strcpy(buf, "icky things", len);
  } else {
    n = strlen(name);
    if (n >= 2 && name[n - 1] == 'y' && name[n - 2] != 'a' &&
        name[n - 2] != 'e' && name[n - 2] != 'i' && name[n - 2] != 'o' &&
        name[n - 2] != 'u') {
      strnfmt(buf, len, "%.*sies", (int)(n - 1), name);
    } else if ((n >= 2 && ((name[n - 2] == 'c' && name[n - 1] == 'h') ||
                           (name[n - 2] == 's' && name[n - 1] == 'h'))) ||
               name[n - 1] == 's' || name[n - 1] == 'x' ||
               name[n - 1] == 'z') {
      strnfmt(buf, len, "%ses", name);
    } else {
      strnfmt(buf, len, "%ss", name);
    }
  }
}

static void write_undetected_monsters_line(ang_file *fo, uint32_t detect_caps) {
  struct undetected_base_group *groups;
  size_t group_count = 0;
  size_t i;
  int total_undead = 0;
  int undetected_undead = 0;
  int total_demon = 0;
  int undetected_demon = 0;
  int undetected_races = 0;
  bool account_undead;
  bool account_demon;
  int base_items = 0;
  int total_items;
  bool first;

  if (detect_caps == 0) {
    file_put(fo, "    Not detected: all monsters\n");
    return;
  }

  if (!z_info || !r_info || z_info->r_max <= 1) {
    return;
  }

  for (i = 1; i < (size_t)z_info->r_max; i++) {
    const struct monster_race *r = &r_info[i];
    bool detected;

    if (!race_is_considered_monster(r))
      continue;

    detected = race_is_detected_by_caps(r, detect_caps, NULL);
    if (!detected)
      undetected_races++;

    if (rf_has(r->flags, RF_UNDEAD)) {
      total_undead++;
      if (!detected)
        undetected_undead++;
    }
    if (rf_has(r->flags, RF_DEMON)) {
      total_demon++;
      if (!detected)
        undetected_demon++;
    }
  }

  if (undetected_races == 0) {
    file_put(fo, "    Not detected: none\n");
    return;
  }

  account_undead = (total_undead > 0 && undetected_undead == total_undead);
  account_demon = (total_demon > 0 && undetected_demon == total_demon);

  groups = mem_zalloc((size_t)z_info->r_max * sizeof(*groups));

  for (i = 1; i < (size_t)z_info->r_max; i++) {
    const struct monster_race *r = &r_info[i];
    bool weird_only = false;
    bool detected;
    size_t g;
    size_t found = (size_t)-1;

    if (!race_is_considered_monster(r))
      continue;
    if (account_undead && rf_has(r->flags, RF_UNDEAD))
      continue;
    if (account_demon && rf_has(r->flags, RF_DEMON))
      continue;

    detected = race_is_detected_by_caps(r, detect_caps, &weird_only);

    for (g = 0; g < group_count; g++) {
      if (groups[g].base == r->base) {
        found = g;
        break;
      }
    }
    if (found == (size_t)-1) {
      found = group_count++;
      groups[found].base = r->base;
    }

    groups[found].total++;
    if (!detected) {
      groups[found].undetected++;
      if (weird_only)
        groups[found].weird_only++;
      else
        groups[found].non_weird++;
    }
  }

  for (i = 0; i < group_count; i++) {
    if (groups[i].undetected > 0)
      base_items++;
  }
  total_items = (account_undead ? 1 : 0) + (account_demon ? 1 : 0) + base_items;

  /* When only narrow filters are available (no Detect Monsters, Detect Life,
   * or ESP), avoid dumping dozens of monster base names. */
  if (!(detect_caps &
        (DETECT_CAP_VISIBLE | DETECT_CAP_LIVING | DETECT_CAP_ESP)) &&
      total_items > 12) {
    bool need_comma = false;

    file_put(fo, "    Not detected: ");
    if (detect_caps & DETECT_CAP_INVISIBLE) {
      file_put(fo, "non-invisible");
      need_comma = true;
    }
    if (detect_caps & DETECT_CAP_EVIL) {
      if (need_comma)
        file_put(fo, ", ");
      file_put(fo, "non-evil");
      need_comma = true;
    }
    if (detect_caps & DETECT_CAP_FEARFUL) {
      if (need_comma)
        file_put(fo, ", ");
      file_put(fo, "fearless");
      need_comma = true;
    }
    if (detect_caps & DETECT_CAP_SOUL) {
      if (need_comma)
        file_put(fo, ", ");
      file_put(fo, "soulless");
    }
    file_put(fo, " monsters\n");
    mem_free(groups);
    return;
  }

  file_put(fo, "    Not detected: ");
  first = true;

  if (account_undead) {
    file_put(fo, "undead");
    first = false;
  }
  if (account_demon) {
    if (!first)
      file_put(fo, ", ");
    file_put(fo, "demons");
    first = false;
  }

  for (i = 0; i < group_count; i++) {
    char plural_buf[128];

    if (groups[i].undetected == 0)
      continue;

    format_monster_base_plural(groups[i].base->name, plural_buf,
                               sizeof(plural_buf));
    if (!first)
      file_put(fo, ", ");
    if (groups[i].undetected < groups[i].total) {
      file_putf(fo, "some %s", plural_buf);
    } else {
      file_put(fo, plural_buf);
    }
    if (groups[i].non_weird == 0 && groups[i].weird_only > 0) {
      file_put(fo, " (weird mind)");
    }
    first = false;
  }

  file_put(fo, "\n");
  mem_free(groups);
}

static void write_activations_section(ang_file *fo) {
  bool header_written = false;
  int i;

  for (i = 0; i < player->body.count; i++) {
    const struct object *obj = slot_object(player, i);
    char name_buf[320];
    char activation_desc[256];

    if (!obj || !obj_is_activatable(obj))
      continue;

    object_desc(name_buf, sizeof(name_buf), obj, ODESC_PREFIX | ODESC_FULL,
                player);
    if (object_effect_is_known(obj)) {
      format_activation_desc(obj, activation_desc, sizeof(activation_desc));
    } else {
      my_strcpy(activation_desc, "unknown", sizeof(activation_desc));
    }

    if (!header_written) {
      file_put(fo, "\nActivations:\n");
      header_written = true;
    }
    file_putf(fo, "%s\n", name_buf);
    file_putf(fo, "    %s\n", activation_desc);
  }

  for (i = 0; i < z_info->pack_size; i++) {
    const struct object *obj = player->upkeep->inven[i];
    char name_buf[320];
    char activation_desc[256];

    if (!obj || !obj_is_activatable(obj))
      continue;

    object_desc(name_buf, sizeof(name_buf), obj, ODESC_PREFIX | ODESC_FULL,
                player);
    if (object_effect_is_known(obj)) {
      format_activation_desc(obj, activation_desc, sizeof(activation_desc));
    } else {
      my_strcpy(activation_desc, "unknown", sizeof(activation_desc));
    }

    if (!header_written) {
      file_put(fo, "\nActivations:\n");
      header_written = true;
    }
    file_putf(fo, "%s\n", name_buf);
    file_putf(fo, "    %s\n", activation_desc);
  }
}

static void write_utility_categories_section(ang_file *fo) {
  const int max_entries = 512;
  struct utility_action *entries =
      mem_zalloc((size_t)max_entries * sizeof(*entries));
  uint32_t detect_caps = 0;
  int count = 0;
  int cat;

  collect_utility_actions(entries, &count, max_entries, &detect_caps);

  file_put(fo, "\n");
  for (cat = 0; cat < UTIL_CAT_MAX; cat++) {
    uint32_t mask = (1u << cat);
    bool any = false;
    int i;

    file_putf(fo, "%s:\n", utility_category_names[cat]);
    for (i = 0; i < count; i++) {
      if (entries[i].cats & mask) {
        file_putf(fo, "    %s\n", entries[i].name);
        any = true;
      }
    }
    if (!any) {
      file_put(fo, "-   (MISSING)\n");
    }
    if (cat == UTIL_CAT_DETECT_MONSTERS) {
      write_undetected_monsters_line(fo, detect_caps);
    }
  }

  mem_free(entries);
}

static void write_best_actions_file(const struct attack_action_summary *actions,
                                    int action_count,
                                    const struct monster *top_threat) {
  char path[1024];
  ang_file *fo;
  int i;
  int damage_count = 0;

  path_build(path, sizeof(path), ANGBAND_DIR_USER, "BestActions.txt");
  fo = file_open(path, MODE_WRITE, FTYPE_TEXT);
  if (!fo)
    return;

  /* Write top threat info using only player-known information */
  if (top_threat && top_threat->race) {
    const struct monster_lore *lore = get_lore(top_threat->race);
    double expected_rounds =
        estimate_expected_rounds_until_death(top_threat, lore);
    double worst_rounds = 999.9;

    (void)estimate_worst_rounds_until_death(top_threat, lore, &worst_rounds);

    file_putf(fo, "%s, health: %s", top_threat->race->name,
              known_monster_health_desc(top_threat));
    if (monster_hp_known(lore)) {
      file_putf(fo, ", avgHp: %d", top_threat->race->avg_hp);
    } else {
      file_put(fo, ", avgHp: unknown");
    }
    file_putf(fo, ", speed: %d", known_monster_speed(top_threat, lore));
    if (monster_ac_known(lore)) {
      file_putf(fo, ", AC: %d", top_threat->race->ac);
    } else {
      file_put(fo, ", AC: unknown");
    }
    file_putf(fo, ", expectedRounds: %.1f, worstRounds: %.1f\n\n",
              expected_rounds, worst_rounds);
  }

  /* Write column headers */
  file_put(fo, "expDam minDam failPct ttk  spCost dam/sp action\n");

  /* Write best attack actions (limit to 8 non-form-change actions + form changes) */
  for (i = 0; i < action_count; i++) {
    if (!actions[i].is_form_change && damage_count >= 8)
      continue;

    /* Format: expDam minDam failPct ttk spCost dam/sp action */
    file_putf(fo, "%6.1f %6.1f", actions[i].expected_damage,
              actions[i].min_damage);
    if (actions[i].fail_unknown) {
      file_put(fo, "    n/a");
    } else {
      file_putf(fo, " %6.1f", actions[i].fail_pct);
    }
    if (actions[i].ttk_unknown) {
      file_put(fo, "  n/a");
    } else {
      file_putf(fo, " %4.1f", actions[i].time_to_kill);
    }

    if (actions[i].sp_cost > 0) {
      file_putf(fo, " %6d", actions[i].sp_cost);
      if (actions[i].expected_damage_per_sp > 0) {
        file_putf(fo, " %6.2f", actions[i].expected_damage_per_sp);
      } else {
        file_putf(fo, " %6s", "");
      }
    } else {
      file_putf(fo, "%14s", "");
    }

    file_putf(fo, "  %s", actions[i].name);
    if (actions[i].is_form_change) {
      char weapon_name[180];

      if (actions[i].form_weapon) {
        object_desc(weapon_name, sizeof(weapon_name),
                    actions[i].form_weapon, ODESC_PREFIX | ODESC_FULL,
                    player);
      } else {
        my_strcpy(weapon_name, "unarmed", sizeof(weapon_name));
      }
      file_putf(fo, " with %s", weapon_name);
    }
    file_put(fo, "\n");

    if (!actions[i].is_form_change)
      damage_count++;
  }

  write_activations_section(fo);
  write_utility_categories_section(fo);

  file_close(fo);
}

static bool compute_launcher_state(const struct object *launcher,
                                   struct player_state *state_out) {
  int shooting_slot = find_slot_by_name(player, "shooting");

  if (!launcher || shooting_slot < 0 || !state_out)
    return false;

  return calc_bonuses_for_swap(NULL, shooting_slot, launcher, true, state_out);
}

static void write_missile_eval(ang_file *fo, const struct object *ammo,
                               const struct monster *top_threat) {
  const struct object *best_launcher = NULL;
  struct player_state best_state;
  int best_to_hit = 0;
  double best_avg_shot = 0.0;
  double best_avg_round = 0.0;
  double best_avg_round_vs_top = 0.0;
  bool found = false;
  const struct object *obj;
  const struct monster_lore *top_lore;
  bool ac_known;
  int ammo_dd;
  int ammo_ds;

  if (!ammo || !tval_is_ammo(ammo))
    return;

  /* Don't leak damage for unidentified items */
  if (!object_fully_known(ammo))
    return;

  ammo_dd = ammo->known && ammo->known->dd > 0 ? ammo->known->dd : ammo->dd;
  ammo_ds = ammo->known && ammo->known->ds > 0 ? ammo->known->ds : ammo->ds;
  if (ammo_dd <= 0 || ammo_ds <= 0)
    return;

  top_lore =
      (top_threat && top_threat->race) ? get_lore(top_threat->race) : NULL;
  ac_known = (top_threat && top_threat->race && monster_ac_known(top_lore));

  for (obj = player->gear; obj; obj = obj->next) {
    struct player_state local_state;
    int to_hit;
    int hit_pct = 0;
    double per_hit;
    double per_round;
    double per_round_vs_top;

    if (!tval_is_launcher(obj))
      continue;
    if (!launcher_matches_ammo(obj, ammo->tval))
      continue;
    if (!compute_launcher_state(obj, &local_state))
      continue;

    to_hit = local_state.skills[SKILL_TO_HIT_BOW] +
             (object_to_hit(ammo) + local_state.to_h + object_to_hit(obj)) *
                 BTH_PLUS_ADJ;

    per_hit = ammo_dd * (ammo_ds + 1) / 2.0;
    per_hit += object_to_dam(ammo);
    per_hit += object_to_dam(obj);
    per_hit *= MAX(1, local_state.ammo_mult);
    if (per_hit < 0)
      per_hit = 0;

    if (ac_known) {
      random_chance hit;
      hit_chance(&hit, to_hit, top_threat->race->ac);
      hit_pct = random_chance_scaled(hit, 100);
    }

    per_round = per_hit * (local_state.num_shots / 10.0);
    per_round_vs_top = ac_known ? per_round * (hit_pct / 100.0) : per_round;

    if (!found || per_round_vs_top > best_avg_round_vs_top) {
      found = true;
      best_launcher = obj;
      best_state = local_state;
      best_to_hit = to_hit;
      best_avg_shot = per_hit;
      best_avg_round = per_round;
      best_avg_round_vs_top = per_round_vs_top;
    }
  }

  if (!found)
    return;

  file_put(fo, ", missileEval: { bestLauncher: ");
  {
    char launcher_name[200];
    object_desc(launcher_name, sizeof(launcher_name), best_launcher,
                ODESC_PREFIX | ODESC_FULL, player);
    (void)put_json_string(fo, launcher_name);
  }
  file_putf(fo, ", shotsPerRound: %.2f", best_state.num_shots / 10.0);
  file_putf(fo, ", toHitWithBestLauncher: %d", best_to_hit);
  file_putf(fo, ", avgDamPerShotWithBestLauncher: %.2f", best_avg_shot);
  file_putf(fo, ", avgDamPerRoundWithBestLauncher: %.2f", best_avg_round);
  if (ac_known) {
    random_chance hit;
    int hit_pct;
    hit_chance(&hit, best_to_hit, top_threat->race->ac);
    hit_pct = random_chance_scaled(hit, 100);
    file_putf(fo, ", hitChanceVsTopThreatVisible: %d", hit_pct);
    file_putf(fo, ", avgDamPerRoundVsTopThreat: %.2f",
              best_avg_round_vs_top);
  }
  file_put(fo, " }");
}

static int spell_average_damage(const struct class_spell *spell,
                                bool *has_damage) {
  const struct effect *effect;
  const dice_t *shared_dice = NULL;
  int total = 0;

  *has_damage = false;
  if (!spell)
    return 0;

  for (effect = spell->effect; effect;
       effect = effect_next((struct effect *)effect)) {
    if (effect->index == EF_SET_VALUE) {
      shared_dice = effect->dice;
      continue;
    }
    if (effect->index == EF_CLEAR_VALUE) {
      shared_dice = NULL;
      continue;
    }
    if (!spell_effect_damages(effect))
      continue;

    total += spell_effect_avg_damage(effect, shared_dice);
    *has_damage = true;
  }

  return total;
}

static const char *effect_area_shape(const struct effect *effect) {
  if (!effect)
    return NULL;

  switch (effect->index) {
  case EF_BALL:
  case EF_SPHERE:
  case EF_SPOT:
  case EF_SWARM:
  case EF_STRIKE:
  case EF_STAR_BALL:
    return "ball";

  case EF_BREATH:
  case EF_ARC:
    return "cone";

  case EF_BEAM:
  case EF_SHORT_BEAM:
  case EF_LINE:
  case EF_LASH:
    return "beam";

  case EF_BOLT:
  case EF_BOLT_OR_BEAM:
  case EF_BOLT_STATUS:
  case EF_BOLT_STATUS_DAM:
  case EF_BOLT_AWARE:
    return "bolt";

  case EF_PROJECT_LOS:
  case EF_PROJECT_LOS_AWARE:
  case EF_STAR:
    return "lineOfSight";

  case EF_TOUCH:
  case EF_TOUCH_AWARE:
    return "adjacentArea";

  default:
    return NULL;
  }
}

static void write_item_threat_effects(ang_file *fo, const struct object *obj) {
  struct effect *chain;
  struct effect *effect;
  const dice_t *shared_dice = NULL;
  bool first_effect = true;
  bool has_damage = false;
  int total_avg_damage = 0;

  if (!obj)
    return;

  /* Don't leak threat effects for unidentified items */
  if (!object_fully_known(obj))
    return;

  chain = object_effect(obj);
  if (!chain)
    return;

  file_put(fo, ", threatEffects: { ");
  file_putf(fo, "requiresAim: %s", obj_needs_aim(obj) ? "true" : "false");
  file_put(fo, ", effects: [");

  for (effect = chain; effect; effect = effect_next(effect)) {
    const char *area_shape;
    const char *attack_type;
    char menu_name[160];
    bool this_damages;

    if (effect->index == EF_SET_VALUE) {
      shared_dice = effect->dice;
      continue;
    }
    if (effect->index == EF_CLEAR_VALUE) {
      shared_dice = NULL;
      continue;
    }

    this_damages = spell_effect_damages(effect);
    area_shape = effect_area_shape(effect);
    attack_type = effect_projection(effect);

    if (first_effect) {
      file_put(fo, " ");
    } else {
      file_put(fo, ", ");
    }

    file_put(fo, "{ kind: ");
    if (effect->index >= 0 && effect->index < EF_MAX) {
      (void)put_json_string(fo, effect_kind_names[effect->index]);
    } else {
      (void)put_json_string(fo, "UNKNOWN");
    }

    if (effect_get_menu_name(menu_name, sizeof(menu_name), effect) > 0) {
      file_put(fo, ", summary: ");
      (void)put_json_string(fo, menu_name);
    }

    if (this_damages) {
      int avg = spell_effect_avg_damage(effect, shared_dice);

      has_damage = true;
      total_avg_damage += avg;
      file_putf(fo, ", avgDamage: %d", avg);

      if (attack_type && attack_type[0]) {
        file_put(fo, ", attackType: ");
        (void)put_json_string(fo, attack_type);
      }
    }

    if (area_shape) {
      file_put(fo, ", area: { shape: ");
      (void)put_json_string(fo, area_shape);
      if (effect->radius > 0)
        file_putf(fo, ", radius: %d", effect->radius);
      if (effect->y > 0)
        file_putf(fo, ", maxRange: %d", effect->y);
      if (streq(area_shape, "cone") && effect->other > 0)
        file_putf(fo, ", arcDegrees: %d", effect->other);
      file_put(fo, " }");
    }

    file_put(fo, " }");
    first_effect = false;
  }

  if (first_effect) {
    file_put(fo, "]");
  } else {
    file_put(fo, " ]");
  }

  if (has_damage)
    file_putf(fo, ", totalAvgDamage: %d", total_avg_damage);

  file_put(fo, " }");
}

static void write_available_spells(ang_file *fo) {
  bool first = true;
  bool *seen;
  const struct object *obj;

  file_put(fo, "  availableSpells: [");
  if (!player || player->class->magic.total_spells <= 0) {
    file_put(fo, "],\n");
    return;
  }

  seen = mem_zalloc((size_t)player->class->magic.total_spells * sizeof(*seen));

  for (obj = player->gear; obj; obj = obj->next) {
    const struct class_book *book = player_object_to_book(player, obj);
    int i;

    if (!book)
      continue;

    for (i = 0; i < book->num_spells; i++) {
      int sidx = book->spells[i].sidx;
      const struct class_spell *spell;
      bool learned;
      bool forgotten;
      bool castable_now;
      bool has_damage;
      int avg_damage;
      int min_damage = 0;
      const char *attack_types[16];
      int attack_type_count = 0;
      const struct effect *effect;
      const dice_t *shared_dice = NULL;

      if (sidx < 0 || sidx >= player->class->magic.total_spells)
        continue;
      if (seen[sidx])
        continue;
      seen[sidx] = true;

      spell = spell_by_index(player, sidx);
      if (!spell)
        continue;

      learned = (player->spell_flags[sidx] & PY_SPELL_LEARNED) != 0;
      forgotten = (player->spell_flags[sidx] & PY_SPELL_FORGOTTEN) != 0;
      castable_now = learned && !forgotten && spell->smana <= player->csp;
      avg_damage = spell_average_damage(spell, &has_damage);

      for (effect = spell->effect; effect;
           effect = effect_next((struct effect *)effect)) {
        const char *projection;
        int j;
        bool exists = false;

        if (effect->index == EF_SET_VALUE) {
          shared_dice = effect->dice;
          continue;
        }
        if (effect->index == EF_CLEAR_VALUE) {
          shared_dice = NULL;
          continue;
        }
        if (!spell_effect_damages(effect))
          continue;

        min_damage += effect_min_damage(effect, shared_dice);

        if ((effect->index == EF_PROJECT_LOS ||
             effect->index == EF_PROJECT_LOS_AWARE) &&
            effect->subtype >= 0 && effect->subtype < ELEM_MAX)
          projection = projections[effect->subtype].player_desc;
        else
          projection = effect_projection(effect);
        if (!projection || !projection[0])
          continue;

        for (j = 0; j < attack_type_count; j++) {
          if (streq(attack_types[j], projection)) {
            exists = true;
            break;
          }
        }
        if (!exists && attack_type_count < (int)(sizeof(attack_types) /
                                                 sizeof(attack_types[0])))
          attack_types[attack_type_count++] = projection;
      }

      if (first) {
        file_put(fo, "\n");
      } else {
        file_put(fo, ",\n");
      }

      file_put(fo, "    { name: ");
      (void)put_json_string(fo, spell->name);
      file_putf(fo, ", manaCost: %d", spell->smana);
      file_putf(fo, ", failChance: %d", spell_chance(sidx));
      if (forgotten)
        file_put(fo, ", forgotten: true");
      file_putf(fo, ", castableNow: %s", castable_now ? "true" : "false");
      if (has_damage) {
        file_putf(fo, ", avgDamagePerTarget: %d", avg_damage);
        file_putf(fo, ", minDamagePerTarget: %d", min_damage);
        file_put(fo, ", attackTypes: ");
        if (attack_type_count > 0) {
          int j;

          file_put(fo, "[");
          for (j = 0; j < attack_type_count; j++) {
            if (j > 0)
              file_put(fo, ", ");
            (void)put_json_string(fo, attack_types[j]);
          }
          file_put(fo, "]");
        } else {
          file_put(fo, "[\"untyped\"]");
        }

        file_put(fo, ", areasOfEffect: [");
        {
          bool first_area = true;

          for (effect = spell->effect; effect;
               effect = effect_next((struct effect *)effect)) {
            const char *shape;

            if (effect->index == EF_SET_VALUE ||
                effect->index == EF_CLEAR_VALUE)
              continue;
            if (!spell_effect_damages(effect))
              continue;

            shape = effect_area_shape(effect);
            if (!shape)
              shape = "singleTarget";

            if (!first_area)
              file_put(fo, ", ");
            file_put(fo, "{ shape: ");
            (void)put_json_string(fo, shape);
            if (effect->radius > 0)
              file_putf(fo, ", radius: %d", effect->radius);
            if (effect->y > 0)
              file_putf(fo, ", maxRange: %d", effect->y);
            if (streq(shape, "cone") && effect->other > 0)
              file_putf(fo, ", arcDegrees: %d", effect->other);
            if (effect->index == EF_PROJECT_LOS ||
                effect->index == EF_PROJECT_LOS_AWARE) {
              file_put(fo, ", maxSquaresAffected: null");
              if (effect->subtype == PROJ_MON_CRUSH)
                file_put(fo, ", damageCondition: \"target HP must be lower "
                             "than rolled damage\"");
              else if (effect->subtype == PROJ_MON_DRAIN)
                file_put(fo, ", targetRestriction: \"living monsters\"");
              else if (effect->subtype == PROJ_DISP_UNDEAD)
                file_put(fo, ", targetRestriction: \"undead monsters\"");
              else if (effect->subtype == PROJ_DISP_EVIL)
                file_put(fo, ", targetRestriction: \"evil monsters\"");
              else if (effect->subtype == PROJ_LIGHT_WEAK)
                file_put(fo, ", targetRestriction: \"light-sensitive "
                             "monsters\"");
              else if (effect->subtype == PROJ_KILL_WALL)
                file_put(fo, ", targetRestriction: \"rock-sensitive "
                             "monsters\"");
            } else {
              file_putf(fo, ", maxSquaresAffected: %d",
                        estimate_max_aoe_squares(effect, shape));
            }
            if (effect->index == EF_JUMP_AND_BITE)
              file_put(fo, ", targetRestriction: \"closest targetable living "
                           "monster; requires an open adjacent square without "
                           "a player trap or web\"");
            file_put(fo, " }");
            first_area = false;
          }
        }
        file_put(fo, "]");
      }
      file_put(fo, " }");

      first = false;
    }
  }

  if (!first)
    file_put(fo, "\n");
  file_put(fo, "  ],\n");

  mem_free(seen);
}

static void format_activation_desc(const struct object *obj, char *buf,
                                   size_t len) {
  struct effect *eff = object_effect(obj);

  if (obj->activation && obj->activation->desc) {
    my_strcpy(buf, obj->activation->desc, len);
  } else if (obj->activation && obj->activation->name) {
    my_strcpy(buf, obj->activation->name, len);
  } else if (eff) {
    if (effect_get_menu_name(buf, len, eff) == 0)
      my_strcpy(buf, "activatable", len);
  } else {
    my_strcpy(buf, "unknown", len);
  }
}

/* Based on the adaptation of Exo's patch to frogcomposband. */
bool save_charoutput(void) {
  char path[1024];
  ang_file *fo;
  struct monster *top_threat = NULL;
  struct danger_profile danger;
  struct mitigation_profile mitigation;
  int i;
  int top_threat_score = -100000;
  bool first_inventory;

  path_build(path, sizeof(path), ANGBAND_DIR_USER, "CharOutput.txt");
  fo = file_open(path, MODE_WRITE, FTYPE_TEXT);
  if (!fo)
    return false;

  read_player_mitigations(&mitigation);
  memset(&danger, 0, sizeof(danger));

  if (player->timed[TMD_IMAGE] == 0) {
    if (target_okay()) {
      struct monster *targeted = target_get_monster();
      if (targeted && targeted->race && targeted->hp > 0 &&
          monster_is_obvious(targeted)) {
        top_threat = targeted;
      }
    }

    if (!top_threat) {
      for (i = 1; i < cave_monster_max(cave); i++) {
        struct monster *mon = cave_monster(cave, i);
        const struct monster_lore *lore;
        bitflag known_flags[RF_SIZE];
        bitflag known_spells[RSF_SIZE];
        bool has_known_ranged;
        int dist;
        int score;

        if (!mon || !mon->race)
          continue;
        if (mon->hp <= 0)
          continue;
        if (!monster_is_obvious(mon))
          continue;

        lore = get_lore(mon->race);
        get_known_monster_flags(mon->race, lore, known_flags);
        get_known_monster_spell_flags(mon->race, lore, known_spells);
        has_known_ranged = !rsf_is_empty(known_spells) ||
                           (lore && (lore->spell_freq_known ||
                                     lore->innate_freq_known ||
                                     lore->all_known) &&
                            (mon->race->freq_spell > 0 ||
                             mon->race->freq_innate > 0));

        dist = distance(player->grid, mon->grid);

        score = 0;
        score += known_monster_speed(mon, lore) - player->state.speed;
        score += (dist <= 1) ? 25 : (10 - MIN(dist, 10));
        score += rf_has(known_flags, RF_UNIQUE) ? 20 : 0;
        score += rf_has(known_flags, RF_INVISIBLE) ? 8 : 0;
        score += has_known_ranged ? 8 : 0;
        score += rf_has(known_flags, RF_TAKE_ITEM) ? 5 : 0;
        score += (mon->m_timed[MON_TMD_SLEEP] > 0) ? -6 : 0;

        if (!top_threat || score > top_threat_score) {
          top_threat = mon;
          top_threat_score = score;
        }
      }
    }
  }

  file_put(fo, "{\n");

  file_put(fo, "  status: {\n");
  file_put(fo, "    activeTimed: [");
  {
    bool first = true;

    for (i = 0; i < TMD_MAX; i++) {
      char timed_buf[128];

      if (player->timed[i] <= 0)
        continue;

      if (!first)
        file_put(fo, ", ");

      strnfmt(timed_buf, sizeof(timed_buf), "%s:%d", timed_effects[i].name,
              player->timed[i]);
      (void)put_json_string(fo, timed_buf);
      first = false;
    }
  }
  file_put(fo, "]\n");
  file_put(fo, "  },\n");

  write_monster_list(fo);

  file_put(fo, "  topThreat: ");
  if (top_threat) {
    const struct monster_lore *lore = get_lore(top_threat->race);
    bitflag known_flags[RF_SIZE];
    double rounds_until_death = 0.0;

    get_known_monster_flags(top_threat->race, lore, known_flags);
    scan_dangerous_attacks(top_threat->race, lore, &danger);

    file_put(fo, "{ ");
    file_put(fo, "name: ");
    (void)put_json_string(fo, top_threat->race->name);
    file_put(fo, ", healthStatus: ");
    (void)put_json_string(fo, known_monster_health_desc(top_threat));
    if (monster_hp_known(lore)) {
      file_putf(fo, ", knownAvgHp: %d", top_threat->race->avg_hp);
    }
    file_putf(fo, ", speed: %d", known_monster_speed(top_threat, lore));
    if (rf_has(known_flags, RF_INVISIBLE))
      file_put(fo, ", isInvisible: true");

    if (estimate_worst_rounds_until_death(top_threat, lore,
                                          &rounds_until_death)) {
      file_putf(fo, ", playerRoundsUntilDeath: %.1f", rounds_until_death);
    } else {
      file_put(fo, ", playerRoundsUntilDeath: null");
    }

    write_monster_recall_fields(fo, top_threat);

    file_put(fo, " }");
  } else {
    file_put(fo, "null");
  }
  file_put(fo, ",\n");

  {
    struct attack_action_summary actions[128];
    int action_count = 0;

    collect_attack_actions(actions, &action_count, 128, top_threat);
    write_best_attack_actions_with_data(fo, actions, action_count, top_threat);
    write_best_actions_file(actions, action_count, top_threat);
  }

  file_put(fo, "  inventory: [\n");
  first_inventory = true;
  for (const struct object *obj = player->gear; obj; obj = obj->next) {
    char name_buf[320];
    const char *category_name;
    struct inventory_help_profile item_help;
    bool equipped;
    bool in_quiver;
    bool helps_top;

    object_desc(name_buf, sizeof(name_buf), obj, ODESC_PREFIX | ODESC_FULL,
                player);
    category_name = tval_find_name(obj->tval);
    if (!category_name)
      category_name = "unknown";

    classify_item_help(obj, name_buf, &item_help);
    equipped = object_is_equipped(player->body, obj);
    in_quiver = object_is_in_quiver(player, obj);
    helps_top = top_threat && helps_against_top_threat(&item_help, &danger);

    if (!first_inventory)
      file_put(fo, ",\n");

    file_put(fo, "    { name: ");
    (void)put_json_string(fo, name_buf);
    file_putf(fo, ", quantity: %d", obj->number);
    file_put(fo, ", category: ");
    (void)put_json_string(fo, category_name);
    if (equipped)
      file_put(fo, ", equipped: true");
    if (in_quiver)
      file_put(fo, ", inQuiver: true");
    if (helps_top)
      file_put(fo, ", helpsAgainstTopThreat: true");

    if (tval_is_melee_weapon(obj))
      write_weapon_eval(fo, obj, top_threat);

    if (tval_is_ammo(obj))
      write_missile_eval(fo, obj, top_threat);

    write_item_threat_effects(fo, obj);

    {
      const char *help_names[] = {
          "healing",  "escape",     "cureConfusion", "cureBlindness",
          "cureFear", "curePoison", "restoreMana",   "detectOrRecon"};
      bool help_enabled[] = {
          item_help.healing,        item_help.escape,
          item_help.cure_confusion, item_help.cure_blindness,
          item_help.cure_fear,      item_help.cure_poison,
          item_help.restore_mana,   item_help.detect_or_recon};

      file_put(fo, ", helps: ");
      put_json_string_array(fo, help_names, help_enabled,
                            sizeof(help_enabled) / sizeof(help_enabled[0]));
    }
    file_put(fo, " }");

    first_inventory = false;
  }
  file_put(fo, "\n  ],\n");

  write_available_spells(fo);

  return file_put(fo, "}") && file_close(fo);
}
