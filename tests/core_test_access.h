#ifndef CORE_TEST_ACCESS_H
#define CORE_TEST_ACCESS_H

#include "pcfx_machine.h"

/* Test-only view of the live machine. The production core object carries no
 * accessor; the -DOVADRIVE_TEST object defines it, and this one declaration is
 * shared by that definition and every witness so a signature drift is a
 * compile error rather than a link- or run-time surprise. */
const struct pcfx_machine *ovadrive_test_active_machine(void);

#endif
