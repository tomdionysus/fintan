/*
 * Fintan - The Full-Text Index
 *
 * Copyright (C) 2026 Tom Cully <mail@tomcully.com>
 * Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
 */

/* A shared library without the plugin's entry, for the loader's test. */

int fintand_test_not_a_plugin(void);
int fintand_test_not_a_plugin(void) { return 0; }
