/*
 * Für Tests, die Teile des Kernels auf dem Entwicklungsrechner übersetzen
 * (mit "-include tests/host_cpu.h"): Interrupts gibt es dort nicht.
 */
#pragma once

#define irq_save    kernel_irq_save
#define irq_restore kernel_irq_restore
#include "../kernel/cpu.h"
#undef irq_save
#undef irq_restore

static inline uint64_t irq_save(void) { return 0; }
static inline void irq_restore(uint64_t flags) { (void)flags; }
