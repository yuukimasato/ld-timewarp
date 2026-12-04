/*
 * timesleep.c - demo/benchmark for libtimewarp
 *
 * Runs `ticks` iterations of "sleep 10ms" and prints both the time the program
 * itself perceives (its virtual clock) and the real wall time (measured by the
 * parent shell). With TIMEWARP_SCALE=10 the perceived time stays ~1s while the
 * real time drops to ~100ms.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

int main(int argc, char **argv)
{
    int ticks = (argc > 1) ? atoi(argv[1]) : 100;
    struct timespec wait = { 0, 10 * 1000 * 1000 }; /* 10 ms */
    struct timespec t0, t1;
    int i;

    clock_gettime(CLOCK_MONOTONIC, &t0);
    for (i = 0; i < ticks; i++)
        nanosleep(&wait, NULL);
    clock_gettime(CLOCK_MONOTONIC, &t1);

    double perceived = (double)(t1.tv_sec - t0.tv_sec) +
                       (double)(t1.tv_nsec - t0.tv_nsec) / 1e9;
    printf("ticks=%d perceived=%.3fs (%.2f ms/tick)\n",
           ticks, perceived, perceived * 1000.0 / ticks);
    return 0;
}
