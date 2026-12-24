/*---------------------------------------------------------------------------*\

  FILE........: nlp.c
  AUTHOR......: David Rowe
  DATE CREATED: 23/3/93

  Non Linear Pitch (NLP) estimation functions.

\*---------------------------------------------------------------------------*/

/*
  Copyright (C) 2009 David Rowe

  All rights reserved.

  This program is free software; you can redistribute it and/or modify
  it under the terms of the GNU Lesser General Public License version 2.1, as
  published by the Free Software Foundation.  This program is
  distributed in the hope that it will be useful, but WITHOUT ANY
  WARRANTY; without even the implied warranty of MERCHANTABILITY or
  FITNESS FOR A PARTICULAR PURPOSE.  See the GNU General Public
  License for more details.

  You should have received a copy of the GNU Lesser General Public License
  along with this program; if not, see <http://www.gnu.org/licenses/>.
*/

#ifndef __NLP__
#define __NLP__

#include "comp.h"
#include "defines.h"

void *nlp_create(C2CONST *c2const);
void nlp_destroy(void *nlp_state);
/* TH-D74 port (local addition): nlp() in pieces, see nlp.c */
#define NLP_STAGE_BINS 136   /* bins nlp_stage_pick() reads: 0 .. PE_FFT_SIZE * DEC / pmin + 1 at 8 kHz */
void nlp_stage_prep(void *nlp_state, float Sn[], int n, float xw[]);
float nlp_stage_pick(void *nlp_state, const float mag[], float *pitch, float *prev_f0);
float nlp(void *nlp_state, float Sn[], int n, float *pitch_samples, COMP Sw[],
          float W[], float *prev_f0);

#endif
