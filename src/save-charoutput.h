/**
 * \file save-charoutput.h
 * \brief Declare interface for saving CharOutput.txt for angband.live
 */
#ifndef INCLUDED_SAVE_CHAROUTPUT_H
#define INCLUDED_SAVE_CHAROUTPUT_H

#include "h-basic.h"

struct effect;
struct monster;

/* Estimate damage assuming the target can be reached and selected. */
bool charoutput_effect_damage(struct effect *chain,
		const struct monster *target, int boost, double *avg_total,
		double *min_total);
bool save_charoutput(void);

#endif /* INCLUDED_SAVE_CHAROUTPUT_H */

