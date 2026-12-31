/*
 *    Copyright 2023 The ChampSim Contributors
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 * http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

#ifndef BUILD_SWITCHES_H
#define BUILD_SWITCHES_H

// Compile-time switches. None of them changes the output. Set one with, for example, CXXFLAGS=-DCHAMPSIM_SLEEP=0.

// 1: a unit without work sleeps until a known time or an incoming message, and the clock skips cycles in which all units sleep.
// 0: every unit is updated in every cycle.
#ifndef CHAMPSIM_SLEEP
#define CHAMPSIM_SLEEP 0
#endif

// 1: a cache, page table walker or DRAM channel without work returns at the start of its update, as in the baseline. Only for measurements without sleeping.
#ifndef CHAMPSIM_EARLY_RETURN
#define CHAMPSIM_EARLY_RETURN 0
#endif

// 1: a cache looks up tags in a contiguous array. 0: it reads them from the block records.
#ifndef CHAMPSIM_TAG_ARRAY
#define CHAMPSIM_TAG_ARRAY 1
#endif

// 1: sets of ring positions are bitmaps. 0: they are lists of positions, sorted when they are read.
#ifndef CHAMPSIM_BITMAPS
#define CHAMPSIM_BITMAPS 1
#endif

#endif
