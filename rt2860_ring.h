// Ring setup for the RT2860/RT3290 family, ported from OpenBSD rt2860.c
// (ISC licence, Copyright (c) Damien Bergamini). Ported to IOKit DMA.
// Status: not compiled or run yet.
#pragma once
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOLib.h>
#include <libkern/OSByteOrder.h>
#include <sys/cdefs.h>
#include <compat.h>
#include <net80211/ieee80211_var.h>
#include "rt2860reg.h"   // struct rt2860_rxd / rt2860_txd (OpenBSD)

#define RT2860_RX_RING_COUNT   128
#define RT2860_TX_RING_COUNT   64
#define RT2860_RX_BUF_SIZE     2048

struct Rt2860RxSlot {
    IOBufferMemoryDescriptor *buf;
    UInt32 paddr;
};

struct Rt2860RxRing {
    IOBufferMemoryDescriptor *desc;
    volatile struct rt2860_rxd *rxd;
    UInt32 paddr;
    Rt2860RxSlot slot[RT2860_RX_RING_COUNT];
    unsigned int cur;
};

struct Rt2860TxRing {
    IOBufferMemoryDescriptor *desc;
    volatile struct rt2860_txd *txd;
    UInt32 paddr;
    int cur;
    int next;
    int queued;
};

bool rt2860AllocRxRing(Rt2860RxRing *ring);
void rt2860ResetRxRing(Rt2860RxRing *ring);
void rt2860FreeRxRing(Rt2860RxRing *ring);

bool rt2860AllocTxRing(Rt2860TxRing *ring);
void rt2860ResetTxRing(Rt2860TxRing *ring);
void rt2860FreeTxRing(Rt2860TxRing *ring);
