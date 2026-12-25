/* fdx - doctor.h: what is wrong with the setup, for /doctor and `fdx doctor`.
 *
 * It only reads: nothing is started, connected to or changed. Each line names
 * the file or the entry and what to do about it. */
#ifndef FDX_DOCTOR_H
#define FDX_DOCTOR_H

#include "config.h"

/* Adds "✗ …" for every group of problems, or one line that there is none.
 * `rules` are the settings that hold in the project. */
void doctor_problems(Sb *b, const Config *rules, const char *project);

/* The program that a hook's command starts and that is not there, malloc'd; NULL
 * when it is, or when the command says it in a way only a shell can read. */
char *doctor_missing_program(const char *command, const char *project);

#endif
