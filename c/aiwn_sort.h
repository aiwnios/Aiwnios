#pragma once
/* Thin typed-sort alias delegating to AIR's single-source-of-truth stable
 * branchless Fluxsort + Powersort + Quadsort (vendor/air/include/air/sort.h). */
#include "air/sort.h"

#define aiwn_sort_node_power air_sort_node_power
#define aiwn_sort_log2_floor air_sort_log2_size
#define AIWN_DEFINE_SORT(NAME, T, LESS) AIR_DEFINE_SORT(NAME, T, LESS)
