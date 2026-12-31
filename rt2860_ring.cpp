// Ported from OpenBSD rt2860.c:
//   rt2860_alloc_rx_ring, rt2860_reset_rx_ring, rt2860_free_rx_ring
//   rt2860_alloc_tx_ring, rt2860_reset_tx_ring, rt2860_free_tx_ring
// Changes from OpenBSD:
//   - bus_dma calls become IOBufferMemoryDescriptor with a physical mask below 4 GB.
//   - RX buffers are 2 KB IOBuffers per slot, not mbufs (mbuf hand-off comes later).
//   - The TX data pool (per-frame slots) is not here yet; it's part of the TX path.
#include "rt2860_ring.h"

// Allocate physically contiguous memory below 4 GB (the chip uses 32-bit DMA pointers).
static IOBufferMemoryDescriptor *allocDmaBuffer(size_t size, UInt32 *paddrOut)
{
    IOBufferMemoryDescriptor *buf = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(
        kernel_task,
        kIODirectionInOut | kIOMemoryPhysicallyContiguous,
        size,
        0x00000000FFFFFFFFULL);
    if (!buf)
        return NULL;
    if (buf->prepare() != kIOReturnSuccess) {
        buf->release();
        return NULL;
    }
    IOPhysicalAddress pa = buf->getPhysicalAddress();
    if (pa == 0 || pa > 0xFFFFFFFFULL) {
        buf->complete();
        buf->release();
        return NULL;
    }
    bzero(buf->getBytesNoCopy(), size);
    *paddrOut = (UInt32)pa;
    return buf;
}

bool rt2860AllocRxRing(Rt2860RxRing *ring)
{
    bzero(ring, sizeof(*ring));
    size_t size = RT2860_RX_RING_COUNT * sizeof(struct rt2860_rxd);

    ring->desc = allocDmaBuffer(size, &ring->paddr);
    if (!ring->desc)
        return false;
    ring->rxd = (volatile struct rt2860_rxd *)ring->desc->getBytesNoCopy();

    for (int i = 0; i < RT2860_RX_RING_COUNT; i++) {
        Rt2860RxSlot *slot = &ring->slot[i];
        slot->buf = allocDmaBuffer(RT2860_RX_BUF_SIZE, &slot->paddr);
        if (!slot->buf) {
            rt2860FreeRxRing(ring);
            return false;
        }
        ring->rxd[i].sdp0 = OSSwapHostToLittleInt32(slot->paddr);
        ring->rxd[i].sdl0 = OSSwapHostToLittleInt16(RT2860_RX_BUF_SIZE);
    }
    return true;
}

// OpenBSD rt2860_reset_rx_ring: clear the DDONE bit so the chip can reuse each slot.
void rt2860ResetRxRing(Rt2860RxRing *ring)
{
    for (int i = 0; i < RT2860_RX_RING_COUNT; i++)
        ring->rxd[i].sdl0 &= ~OSSwapHostToLittleInt16(RT2860_RX_DDONE);
    ring->cur = 0;
}

void rt2860FreeRxRing(Rt2860RxRing *ring)
{
    for (int i = 0; i < RT2860_RX_RING_COUNT; i++) {
        Rt2860RxSlot *slot = &ring->slot[i];
        if (slot->buf) {
            slot->buf->complete();
            slot->buf->release();
            slot->buf = NULL;
        }
    }
    if (ring->desc) {
        ring->desc->complete();
        ring->desc->release();
        ring->desc = NULL;
    }
    ring->rxd = NULL;
}

bool rt2860AllocTxRing(Rt2860TxRing *ring)
{
    bzero(ring, sizeof(*ring));
    size_t size = RT2860_TX_RING_COUNT * sizeof(struct rt2860_txd);

    ring->desc = allocDmaBuffer(size, &ring->paddr);
    if (!ring->desc)
        return false;
    ring->txd = (volatile struct rt2860_txd *)ring->desc->getBytesNoCopy();
    return true;
}

// OpenBSD rt2860_reset_tx_ring (data slots are freed by the TX path, not here).
void rt2860ResetTxRing(Rt2860TxRing *ring)
{
    ring->queued = 0;
    ring->cur = 0;
    ring->next = 0;
}

void rt2860FreeTxRing(Rt2860TxRing *ring)
{
    if (ring->desc) {
        ring->desc->complete();
        ring->desc->release();
        ring->desc = NULL;
    }
    ring->txd = NULL;
}
