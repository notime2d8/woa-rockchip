// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
// Finds the controller by name, runs its pin while `during` looks, closes it.
bool WinrtPwm(const wchar_t *name, double hz, double share, void (*during)(void *), void *context, char *words, int size);
