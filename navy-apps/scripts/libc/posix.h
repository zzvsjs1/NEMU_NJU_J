/* Bare-metal Newlib hides this declaration, but libos supplies lstat and
 * Newlib's optional glob and tree walkers depend on it. */
#include <sys/stat.h>

int lstat(const char *restrict path, struct stat *restrict status);
