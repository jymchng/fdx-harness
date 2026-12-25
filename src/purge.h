/* fdx - purge.h: `fdx purge [path]`, delete what fdx keeps about a project. */
#ifndef FDX_PURGE_H
#define FDX_PURGE_H

/* argv[0] is "purge". 0: done, or nothing was wanted. 1: nothing found, or
 * something could not be deleted. 2: wrong use. */
int purge_cli(int argc, char **argv);

#endif
