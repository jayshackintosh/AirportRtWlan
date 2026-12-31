// Ported from OpenBSD rt2860.c: the ring section of rt2860_init and rt2860_txrx_enable.
// Register writes use OSWriteLittleInt32 on the mapped BAR, as the rest of the layer does.
#include "rt2860_regs.h"
#include "rt2860reg.h"

static inline UInt32 regRead(volatile uint8_t *regs, UInt32 off) {
    return OSReadLittleInt32(regs, off);
}

static inline void regWrite(volatile uint8_t *regs, UInt32 off, UInt32 v) {
    OSWriteLittleInt32(regs, off, v);
    OSSynchronizeIO();
}

void rt2860WriteRingRegs(volatile uint8_t *regs,
                         const Rt2860TxRing txq[6],
                         const Rt2860RxRing *rxq)
{
    // OpenBSD: init Tx rings (4 EDCAs + HCCA + Mgt)
    for (int qid = 0; qid < 6; qid++) {
        regWrite(regs, RT2860_TX_BASE_PTR(qid), txq[qid].paddr);
        regWrite(regs, RT2860_TX_MAX_CNT(qid), RT2860_TX_RING_COUNT);
        regWrite(regs, RT2860_TX_CTX_IDX(qid), 0);
    }

    // OpenBSD: init Rx ring
    regWrite(regs, RT2860_RX_BASE_PTR, rxq->paddr);
    regWrite(regs, RT2860_RX_MAX_CNT, RT2860_RX_RING_COUNT);
    regWrite(regs, RT2860_RX_CALC_IDX, RT2860_RX_RING_COUNT - 1);
}

bool rt2860WaitDmaIdle(volatile uint8_t *regs, int tries)
{
    for (int i = 0; i < tries; i++) {
        UInt32 tmp = regRead(regs, RT2860_WPDMA_GLO_CFG);
        if ((tmp & (RT2860_TX_DMA_BUSY | RT2860_RX_DMA_BUSY)) == 0)
            return true;
        IODelay(1000);
    }
    return false;
}

// OpenBSD rt2860_txrx_enable
bool rt2860TxRxEnable(volatile uint8_t *regs, bool monitorMode, bool staMode)
{
    // enable Tx/Rx DMA engine
    regWrite(regs, RT2860_MAC_SYS_CTRL, RT2860_MAC_TX_EN);
    if (!rt2860WaitDmaIdle(regs, 200))
        return false;

    IODelay(50);

    UInt32 tmp = regRead(regs, RT2860_WPDMA_GLO_CFG);
    tmp |= RT2860_RX_DMA_EN | RT2860_TX_DMA_EN |
           (RT2860_WPDMA_BT_SIZE64 << RT2860_WPDMA_BT_SIZE_SHIFT);
    regWrite(regs, RT2860_WPDMA_GLO_CFG, tmp);

    // set Rx filter
    tmp = RT2860_DROP_CRC_ERR | RT2860_DROP_PHY_ERR;
    if (!monitorMode) {
        tmp |= RT2860_DROP_UC_NOME | RT2860_DROP_DUPL |
               RT2860_DROP_CTS | RT2860_DROP_BA | RT2860_DROP_ACK |
               RT2860_DROP_VER_ERR | RT2860_DROP_CTRL_RSV |
               RT2860_DROP_CFACK | RT2860_DROP_CFEND;
        if (staMode)
            tmp |= RT2860_DROP_RTS | RT2860_DROP_PSPOLL;
    }
    regWrite(regs, RT2860_RX_FILTR_CFG, tmp);

    regWrite(regs, RT2860_MAC_SYS_CTRL, RT2860_MAC_RX_EN | RT2860_MAC_TX_EN);
    return true;
}
