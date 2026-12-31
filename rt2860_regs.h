// Register setup for the RT2860/RT3290 family: point the chip at the rings,
// then turn the DMA engine on. Ported from OpenBSD rt2860.c
// (rt2860_init ring section and rt2860_txrx_enable), ISC licence.
// Status: not compiled or run yet.
#pragma once
#include <IOKit/IOLib.h>
#include "rt2860_ring.h"

// Write base address, size and index for all six TX rings and the RX ring.
void rt2860WriteRingRegs(volatile uint8_t *regs,
                         const Rt2860TxRing txq[6],
                         const Rt2860RxRing *rxq);

// Wait until the TX and RX DMA engines are idle. Returns false on timeout.
bool rt2860WaitDmaIdle(volatile uint8_t *regs, int tries);

// Enable TX and RX DMA and the MAC, and set the RX filter.
// Returns false if the DMA engine never went idle.
bool rt2860TxRxEnable(volatile uint8_t *regs, bool monitorMode, bool staMode);
