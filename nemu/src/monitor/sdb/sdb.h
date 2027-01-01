/// @file
/// @brief Debugger mode, watchpoints and expression evaluation.

#pragma once

#include <common.h>

/** @brief Return true when SDB skips interactive commands and the UART may use stdin. */
bool sdb_is_batch_mode(void);

// Watch point
void addWp(char *exprs);

void delWp(const int n);

bool checkEachWpAndPrint();

void printWpByInfoCommand();

// Eval expr
word_t expr(char *e, bool *success);
