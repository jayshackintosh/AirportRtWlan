// SPDX-License-Identifier: GPL-2.0-or-later
// RT3290 back end for AirportItlwm, milestone 4: scanning and joining, 802.11b/g,
// software encryption, fixed transmit rates. Hardware code from OpenBSD rt2860.c (ISC).
#include <HAL/ItlHalService.hpp>
#include <IOKit/IOTimerEventSource.h>
#include <net80211/ieee80211_var.h>
#include <sys/_mbuf.h>

#ifndef __packed
#define __packed __attribute__((packed))
#endif
#include "rt2860reg.h"
#include "rt2860_ring.h"
#include "rt2860_regs.h"
#include "firmware.h"

// State used by the borrowed OpenBSD functions
struct Rt3290Sc {
    volatile uint8_t *regs;
    uint32_t mac_ver, mac_rev, sc_flags;
    const uint8_t *ucode; int ucsize;
    uint8_t freq, rf24_20mhz, rf24_40mhz, patch_dac, ext_2ghz_lna, ext_5ghz_lna;
    uint8_t ntxchains, nrxchains, lna[4];
    int8_t txpow1[64], txpow2[64];
    struct { uint8_t reg, val; } rf[10];
    struct { const char *dv_xname; } sc_dev;
};

#pragma push_macro("DELAY")
#pragma push_macro("printf")
#pragma push_macro("DPRINTF")
#pragma push_macro("KASSERT")
#undef DELAY
#define DELAY(us) IODelay(us)
#undef printf
#define printf IOLog
#undef DPRINTF
#define DPRINTF(x)
#undef KASSERT
#define KASSERT(x)
#ifndef RT2860_PCIE
#define RT2860_PCIE (1 << 2)
#endif
#define rt2860_softc Rt3290Sc
#undef RAL_READ
#undef RAL_WRITE
#undef RAL_BARRIER_WRITE
#undef RAL_BARRIER_READ_WRITE
#undef RAL_WRITE_REGION_1
#undef RAL_SET_REGION_4
#define RAL_READ(sc, r)     OSReadLittleInt32((sc)->regs, (r))
#define RAL_WRITE(sc, r, v) do { OSWriteLittleInt32((sc)->regs, (r), (v)); __sync_synchronize(); } while (0)
#define RAL_BARRIER_WRITE(sc)      __sync_synchronize()
#define RAL_BARRIER_READ_WRITE(sc) __sync_synchronize()
#define RAL_WRITE_REGION_1(sc, off, p, n) \
    do { for (int _i = 0; _i < (n); _i++) (sc)->regs[(off) + _i] = (p)[_i]; } while (0)
#define RAL_SET_REGION_4(sc, off, v, n) \
    do { for (int _i = 0; _i < (n); _i++) RAL_WRITE(sc, (off) + _i * 4, v); } while (0)
#include "ported.h"
#pragma pop_macro("KASSERT")
#pragma pop_macro("DPRINTF")
#pragma pop_macro("printf")
#pragma pop_macro("DELAY")

#define SCAN_TICKS 40          // 40 x 5 ms on each channel
#define NTXBUF RT2860_TX_RING_COUNT
#define TXBUFSZ 2048

class ItlRt3290 : public ItlHalService, public ItlDriverInfo, public ItlDriverController {
    OSDeclareDefaultStructors(ItlRt3290)
public:
    static bool match(IOPCIDevice *d) {
        return d->configRead16(kIOPCIConfigVendorID) == 0x1814 &&
               d->configRead16(kIOPCIConfigDeviceID) == 0x3290;
    }
    bool attach(IOPCIDevice *device) override;
    void detach(IOPCIDevice *device) override;
    IOReturn enable(IONetworkInterface *) override;
    IOReturn disable(IONetworkInterface *) override;
    struct ieee80211com *get80211Controller() override { return &com; }
    ItlDriverInfo *getDriverInfo() override { return this; }
    ItlDriverController *getDriverController() override { return this; }

    const char *getFirmwareVersion() override { return "rt3290"; }
    int16_t getBSSNoise() override { return -90; }
    bool is5GBandSupport() override { return false; }
    int getTxNSS() override { return 1; }
    const char *getFirmwareName() override { return "rt3290"; }
    UInt32 supportedFeatures() override { return 0; }
    const char *getFirmwareCountryCode() override { return "US"; }
    uint32_t getTxQueueSize() override { return 64; }
    void clearScanningFlags() override {}
    IOReturn setMulticastList(IOEthernetAddress *, int) override { return kIOReturnSuccess; }

private:
    struct ieee80211com com;
    Rt3290Sc hw;
    Rt2860RxRing rxq;
    Rt2860TxRing txq[6];
    IOPCIDevice *pci;
    IOMemoryMap *map;
    IOTimerEventSource *timer;
    int (*oldNewState)(struct ieee80211com *, enum ieee80211_state, int);
    int scanTicks, curChan;
    uint32_t frames;
    bool running, inTx;
    IOBufferMemoryDescriptor *txBuf[NTXBUF];
    uint32_t txAddr[NTXBUF], txIdx, txMgmt, txData, rxMgmt, rxData, pollCount;
    uint8_t mcs = 2;
    uint8_t width;              // 0 = 20 MHz, 1 = 40 above, 3 = 40 below
    void setWidth(uint8_t offset);
    uint8_t hwAddr[6];          // the address programmed into the card
    uint32_t rateOk, rateFail;
    void adaptRate(bool ok);
    uint32_t delivered, rxLocked, txLocked, txAcked, txFailed, encryptFail;

    bool allocTxBuffers();
    void writeAddresses(bool withBssid);
    bool txFull();
    void sendFrame(mbuf_t m, struct ieee80211_node *ni);
    void transmit();
    static IOReturn txAction(OSObject *, void *, void *, void *, void *);
    void report();

    bool powerAndFirmware();
    bool startRadio();
    void stopRadio();
    void setChannel(int chan);
    void poll(IOTimerEventSource *src);
    void receive();
    static int baStart(struct ieee80211com *, struct ieee80211_node *, uint8_t);
    static void baStop(struct ieee80211com *, struct ieee80211_node *, uint8_t);
    static int newState(struct ieee80211com *, enum ieee80211_state, int);
    static void startTx(struct _ifnet *ifp);
    static void watchdog(struct _ifnet *ifp) { ieee80211_watchdog(ifp); }
    static int ioctl(struct _ifnet *, u_long, char *) { return 0; }
};
OSDefineMetaClassAndStructors(ItlRt3290, ItlHalService)

bool ItlRt3290::powerAndFirmware() {
    if (rt3290_wlan_enable(&hw)) return false;
    RAL_WRITE(&hw, RT2860_PWR_PIN_CFG, RT2860_IO_RA_PE);
    RAL_WRITE(&hw, RT2860_WPDMA_GLO_CFG, RAL_READ(&hw, RT2860_WPDMA_GLO_CFG) & 0xff0);
    RAL_WRITE(&hw, RT2860_SYS_CTRL, 0xe1f);
    RAL_WRITE(&hw, RT2860_SYS_CTRL, 0xe00);
    return rt2860_load_microcode(&hw) == 0;
}

#define STEP(s) do { pci->setProperty("RT3290-Step", s); IOLog("RT3290-AirPort: %s\n", s); } while (0)

bool ItlRt3290::attach(IOPCIDevice *device) {
    pci = device;
    pci->setMemoryEnable(true);
    pci->setBusMasterEnable(true);
    map = pci->mapDeviceMemoryWithRegister(kIOPCIConfigBaseAddress0);
    if (!map) return false;
    bzero(&hw, sizeof(hw));
    hw.regs = (volatile uint8_t *)map->getVirtualAddress();
    hw.ucode = rt3290_bin;
    hw.ucsize = rt3290_bin_len;
    hw.sc_dev.dv_xname = "RT3290";
    hw.ntxchains = hw.nrxchains = 1;
    uint32_t id = RAL_READ(&hw, 0);
    pci->setProperty("RT3290-AirPort", id, 32);
    hw.mac_ver = id >> 16;
    hw.mac_rev = id & 0xffff;
    if (hw.mac_ver != 0x3290) return false;

    STEP("power and firmware");
    if (!powerAndFirmware()) return false;

    uint16_t val = rt3290_efuse_read_2(&hw, RT2860_EEPROM_FREQ_LEDS);
    hw.freq = (val & 0xff) != 0xff ? val & 0xff : 0;
    hw.lna[0] = RT3090_DEF_LNA;
    for (int i = 0; i < 3; i++) {
        val = rt3290_efuse_read_2(&hw, RT2860_EEPROM_MAC01 + i);
        com.ic_myaddr[2 * i] = val & 0xff;
        com.ic_myaddr[2 * i + 1] = val >> 8;
    }

    STEP("queues");
    if (!rt2860AllocRxRing(&rxq)) return false;
    for (int i = 0; i < 6; i++)
        if (!rt2860AllocTxRing(&txq[i])) return false;

    if (!allocTxBuffers()) return false;

    STEP("net80211");
    com.ic_phytype = IEEE80211_T_OFDM;
    com.ic_opmode = IEEE80211_M_STA;
    com.ic_state = IEEE80211_S_INIT;
    com.ic_caps = IEEE80211_C_WEP | IEEE80211_C_RSN | IEEE80211_C_SHPREAMBLE | IEEE80211_C_SHSLOT;
    com.ic_caps |= IEEE80211_C_QOS;
    com.ic_htcaps = IEEE80211_HTCAP_SGI20 | IEEE80211_HTCAP_SGI40 |
        IEEE80211_HTCAP_CBW20_40;             // 20/40 MHz, 1 stream
    com.ic_htxcaps = 0;
    com.ic_txbfcaps = 0;
    com.ic_aselcaps = 0;
    com.ic_sup_mcs[0] = 0xff;                 // MCS 0-7
    com.ic_sup_rates[IEEE80211_MODE_11B] = ieee80211_std_rateset_11b;
    com.ic_sup_rates[IEEE80211_MODE_11G] = ieee80211_std_rateset_11g;
    for (int c = 1; c <= 11; c++) {
        com.ic_channels[c].ic_freq = ieee80211_ieee2mhz(c, IEEE80211_CHAN_2GHZ);
        com.ic_channels[c].ic_flags = IEEE80211_CHAN_CCK | IEEE80211_CHAN_OFDM |
            IEEE80211_CHAN_DYN | IEEE80211_CHAN_2GHZ | IEEE80211_CHAN_HT;
    }
    com.ic_ibss_chan = &com.ic_channels[0];

    struct _ifnet *ifp = &com.ic_if;
    ifp->if_softc = this;
    ifp->if_flags = IFF_BROADCAST | IFF_SIMPLEX | IFF_MULTICAST;
    ifp->if_ioctl = ioctl;
    ifp->if_start = startTx;
    ifp->if_watchdog = watchdog;
    strlcpy(ifp->if_xname, "rt0", IFNAMSIZ);
    if_attach(ifp);
    ieee80211_ifattach(ifp, getController());
    oldNewState = com.ic_newstate;
    com.ic_newstate = newState;
    com.ic_ampdu_rx_start = baStart;
    com.ic_ampdu_rx_stop = baStop;
    ieee80211_media_init(ifp);

    timer = IOTimerEventSource::timerEventSource(this,
        OSMemberFunctionCast(IOTimerEventSource::Action, this, &ItlRt3290::poll));
    if (!timer || getMainWorkLoop()->addEventSource(timer) != kIOReturnSuccess) return false;
    STEP("attached");
    return true;
}

void ItlRt3290::detach(IOPCIDevice *) {
    stopRadio();
    if (timer) {
        getMainWorkLoop()->removeEventSource(timer);
        timer->release();
        timer = NULL;
    }
}

bool ItlRt3290::allocTxBuffers() {
    for (int i = 0; i < NTXBUF; i++) {
        txBuf[i] = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(kernel_task,
            kIODirectionInOut | kIOMemoryPhysicallyContiguous, TXBUFSZ, 0x00000000FFFFF000ULL);
        if (!txBuf[i] || txBuf[i]->prepare() != kIOReturnSuccess) return false;
        txAddr[i] = (uint32_t)txBuf[i]->getPhysicalAddress();
    }
    return true;
}

// The card must use the same MAC address as macOS, which may be a private one.
void ItlRt3290::writeAddresses(bool withBssid) {
    const uint8_t *a = com.ic_myaddr;
    memcpy(hwAddr, a, 6);
    RAL_WRITE(&hw, RT2860_MAC_ADDR_DW0, a[0] | a[1] << 8 | a[2] << 16 | (uint32_t)a[3] << 24);
    RAL_WRITE(&hw, RT2860_MAC_ADDR_DW1, a[4] | a[5] << 8 | 0xff << 16);
    if (!withBssid || !com.ic_bss) return;
    const uint8_t *b = com.ic_bss->ni_bssid;
    RAL_WRITE(&hw, RT2860_MAC_BSSID_DW0, b[0] | b[1] << 8 | b[2] << 16 | (uint32_t)b[3] << 24);
    RAL_WRITE(&hw, RT2860_MAC_BSSID_DW1, b[4] | b[5] << 8);
}

// The same radio bring-up that worked in the stand-alone driver.
bool ItlRt3290::startRadio() {
    uint32_t tmp;
    int i;
    uint8_t bbp;
    if (!powerAndFirmware()) return false;
    RAL_WRITE(&hw, RT2860_WPDMA_RST_IDX, 0x1003f);
    RAL_WRITE(&hw, RT2860_SYS_CTRL, 0xe1f);
    RAL_WRITE(&hw, RT2860_SYS_CTRL, 0xe00);
    RAL_WRITE(&hw, RT2860_PWR_PIN_CFG, RT2860_IO_RA_PE | RT2860_IO_RF_PE);
    RAL_WRITE(&hw, RT2860_MAC_SYS_CTRL, RT2860_BBP_HRST | RT2860_MAC_SRST);
    RAL_WRITE(&hw, RT2860_MAC_SYS_CTRL, 0);
    for (i = 0; i < (int)(sizeof(rt2860_def_mac) / sizeof(rt2860_def_mac[0])); i++)
        RAL_WRITE(&hw, rt2860_def_mac[i].reg, rt2860_def_mac[i].val);
    RAL_WRITE(&hw, RT2860_TX_SW_CFG0, 0x00000404);
    tmp = RAL_READ(&hw, RT2860_US_CYC_CNT);
    RAL_WRITE(&hw, RT2860_US_CYC_CNT, (tmp & ~0xff) | 0x7d);
    for (i = 0; i < 100; i++) {
        if (!(RAL_READ(&hw, RT2860_MAC_STATUS_REG) &
              (RT2860_RX_STATUS_BUSY | RT2860_TX_STATUS_BUSY))) break;
        IODelay(1000);
    }
    RAL_WRITE(&hw, RT2860_H2M_BBPAGENT, 0);
    RAL_WRITE(&hw, RT2860_H2M_MAILBOX, 0);
    rt2860_mcu_cmd(&hw, RT2860_MCU_CMD_RFRESET, 0, 0);
    IODelay(1000);
    if (rt2860_bbp_init(&hw)) return false;

    rt2860ResetRxRing(&rxq);
    for (i = 0; i < RT2860_RX_RING_COUNT; i++)
        rxq.rxd[i].sdl0 = RT2860_RX_BUF_SIZE;
    for (i = 0; i < 6; i++) rt2860ResetTxRing(&txq[i]);
    rt2860WriteRingRegs(hw.regs, txq, &rxq);
    txIdx = 0;
    mcs = 2;
    width = 0;
    rateOk = rateFail = 0;
    writeAddresses(false);
    RAL_WRITE(&hw, RT2860_WCID_ENTRY(1) + 4, 0);
    RAL_WRITE(&hw, RT2860_MAX_LEN_CFG, 1 << 12 | 1900);   // fits a 2 KB buffer
    RAL_WRITE(&hw, RT2860_INT_MASK, 0);                    // polled
    RAL_SET_REGION_4(&hw, RT2860_WCID_ATTR(0), 0, 256);
    RAL_SET_REGION_4(&hw, RT2860_SKEY_MODE_0_7, 0, 4);
    rt3090_set_rx_antenna(&hw, 0);

    rt5390_rf_init(&hw);
    rt2860_mcu_cmd(&hw, RT2860_MCU_CMD_SLEEP, 0x02ff, 1);
    rt2860_mcu_cmd(&hw, RT2860_MCU_CMD_WAKEUP, 0, 1);
    rt5390_rf_wakeup(&hw);
    bbp = rt2860_mcu_bbp_read(&hw, 3);
    rt2860_mcu_bbp_write(&hw, 3, bbp & ~(1 << 3 | 1 << 4));
    bbp = rt2860_mcu_bbp_read(&hw, 1);
    rt2860_mcu_bbp_write(&hw, 1, bbp & ~(1 << 3 | 1 << 4));
    rt3090_rf_setup(&hw);
    return rt2860TxRxEnable(hw.regs, true, true);   // filtering is done in receive()
}

void ItlRt3290::stopRadio() {
    if (!running) return;
    running = false;
    if (timer) timer->cancelTimeout();
    RAL_WRITE(&hw, RT2860_MAC_SYS_CTRL, 0);
    RAL_WRITE(&hw, RT2860_WPDMA_GLO_CFG, RAL_READ(&hw, RT2860_WPDMA_GLO_CFG) & 0xff0);
    rt2860WaitDmaIdle(hw.regs, 100);
}

IOReturn ItlRt3290::enable(IONetworkInterface *) {
    struct _ifnet *ifp = &com.ic_if;
    if (running) return kIOReturnSuccess;
    STEP("starting radio");
    if (!startRadio()) {
        STEP("radio failed");
        return kIOReturnError;
    }
    running = true;
    ifp->if_flags |= IFF_UP | IFF_RUNNING;
    timer->enable();
    ieee80211_begin_scan(ifp);
#ifdef AIRPORT_WCL
    if (com.ic_event_handler)
        com.ic_event_handler(&com, IEEE80211_EVT_DRIVER_READY, NULL);
#endif
    timer->setTimeoutMS(5);
    STEP("scanning");
    return kIOReturnSuccess;
}

IOReturn ItlRt3290::disable(IONetworkInterface *) {
    struct _ifnet *ifp = &com.ic_if;
    if (!running) return kIOReturnSuccess;
    ifp->if_flags &= ~(IFF_UP | IFF_RUNNING);
    ieee80211_new_state(&com, IEEE80211_S_INIT, -1);
    stopRadio();
    return kIOReturnSuccess;
}

// Radio width, following the Linux rt2800 HT40 settings. Used only once joined.
void ItlRt3290::setWidth(uint8_t offset) {
    if (offset == width) return;
    int primary = ieee80211_chan2ieee(&com, com.ic_bss->ni_chan);
    int center = offset == 1 ? primary + 2 : offset == 3 ? primary - 2 : primary;
    if (center < 1 || center > 11) return;
    bool wide = offset != 0;
    rt5390_set_chan(&hw, center);
    rt2860_select_chan_group(&hw, 0);

    uint8_t rf = rt3090_rf_read(&hw, 30);
    rt3090_rf_write(&hw, 30, wide ? rf | 0x06 : rf & ~0x06);
    uint8_t bbp = rt2860_mcu_bbp_read(&hw, 4);
    rt2860_mcu_bbp_write(&hw, 4, (bbp & ~0x18) | (wide ? 0x10 : 0) | 0x40);
    bbp = rt2860_mcu_bbp_read(&hw, 3);
    rt2860_mcu_bbp_write(&hw, 3, offset == 3 ? bbp | 0x20 : bbp & ~0x20);
    uint32_t band = RAL_READ(&hw, RT2860_TX_BAND_CFG) & ~1;
    RAL_WRITE(&hw, RT2860_TX_BAND_CFG, band | (offset == 3 ? 1 : 0));
    width = offset;
    curChan = primary;
}

void ItlRt3290::setChannel(int chan) {
    if (chan < 1 || chan > 11) return;
    curChan = chan;
    if (width) {                    // back to 20 MHz before tuning
        uint8_t rf = rt3090_rf_read(&hw, 30);
        rt3090_rf_write(&hw, 30, rf & ~0x06);
        uint8_t bbp = rt2860_mcu_bbp_read(&hw, 4);
        rt2860_mcu_bbp_write(&hw, 4, (bbp & ~0x18) | 0x40);
        bbp = rt2860_mcu_bbp_read(&hw, 3);
        rt2860_mcu_bbp_write(&hw, 3, bbp & ~0x20);
        RAL_WRITE(&hw, RT2860_TX_BAND_CFG, RAL_READ(&hw, RT2860_TX_BAND_CFG) & ~1);
        width = 0;
    }
    rt5390_set_chan(&hw, chan);
    rt2860_select_chan_group(&hw, 0);
}

// The router wants to send bundles: tell the card to block-acknowledge them.
int ItlRt3290::baStart(struct ieee80211com *ic, struct ieee80211_node *ni, uint8_t tid) {
    ItlRt3290 *self = (ItlRt3290 *)ic->ic_if.if_softc;
    const uint8_t *a = ni->ni_macaddr;
    uint32_t reg = RT2860_WCID_ENTRY(1);
    uint32_t hi = RAL_READ(&self->hw, reg + 4) & 0x00ff0000;
    RAL_WRITE(&self->hw, reg, a[0] | a[1] << 8 | a[2] << 16 | (uint32_t)a[3] << 24);
    RAL_WRITE(&self->hw, reg + 4, a[4] | a[5] << 8 | hi | (1u << (16 + tid)));
    self->pci->setProperty("RT3290-Bundles", "receiving");
    return 0;
}

void ItlRt3290::baStop(struct ieee80211com *ic, struct ieee80211_node *, uint8_t tid) {
    ItlRt3290 *self = (ItlRt3290 *)ic->ic_if.if_softc;
    uint32_t reg = RT2860_WCID_ENTRY(1) + 4;
    RAL_WRITE(&self->hw, reg, RAL_READ(&self->hw, reg) & ~(1u << (16 + tid)));
}

int ItlRt3290::newState(struct ieee80211com *ic, enum ieee80211_state nstate, int arg) {
    ItlRt3290 *self = (ItlRt3290 *)ic->ic_if.if_softc;
    if (nstate == IEEE80211_S_SCAN && self->running) {
        ieee80211_set_link_state(ic, LINK_STATE_DOWN);
        ieee80211_node_cleanup(ic, ic->ic_bss);
        self->setChannel(ieee80211_chan2ieee(ic, ic->ic_bss->ni_chan));
        self->scanTicks = SCAN_TICKS;
        ic->ic_state = nstate;
        self->pci->setProperty("RT3290-State", "scan");
        return 0;
    }
    if (self->running && nstate >= IEEE80211_S_AUTH && ic->ic_bss) {
        self->setChannel(ieee80211_chan2ieee(ic, ic->ic_bss->ni_chan));
        self->writeAddresses(true);
        self->pci->setProperty("RT3290-State", nstate == IEEE80211_S_AUTH ? "authenticating" :
                               nstate == IEEE80211_S_ASSOC ? "associating" : "joined");
    }
    return self->oldNewState(ic, nstate, arg);
}

bool ItlRt3290::txFull() {
    return (txIdx + 1) % NTXBUF == RAL_READ(&hw, RT2860_TX_DTX_IDX(5)) % NTXBUF;
}

// One 802.11 frame from net80211 -> TXWI + frame in a DMA buffer -> management queue.
void ItlRt3290::sendFrame(mbuf_t m, struct ieee80211_node *ni) {
    struct ieee80211_frame *wh = (struct ieee80211_frame *)mbuf_data(m);
    bool data = (wh->i_fc[0] & IEEE80211_FC0_TYPE_MASK) == IEEE80211_FC0_TYPE_DATA;
    bool secured = wh->i_fc[1] & IEEE80211_FC1_PROTECTED;
    bool group = IEEE80211_IS_MULTICAST(wh->i_addr1);
    if (secured) {
        struct ieee80211_key *k = ieee80211_get_txkey(&com, wh, ni);
        m = ieee80211_encrypt(&com, m, k);          // frees m on failure
        if (!m) { encryptFail++; return; }
        txLocked++;
    }
    size_t len = mbuf_pkthdr_len(m);
    if (len < 24 || len + 2 + sizeof(struct rt2860_txwi) > TXBUFSZ) { mbuf_freem(m); return; }

    uint8_t *buf = (uint8_t *)txBuf[txIdx]->getBytesNoCopy();
    struct rt2860_txwi *wi = (struct rt2860_txwi *)buf;
    uint8_t *f = buf + sizeof(*wi);
    bzero(wi, sizeof(*wi));
    if (mbuf_copydata(m, 0, len, f)) { mbuf_freem(m); return; }
    mbuf_freem(m);
    unsigned pad = 0;
    if (data && (f[0] & 0x80)) {
        memmove(f + 28, f + 26, len - 26);
        f[26] = f[27] = 0;
        pad = 2;
    }

    bool fast = data && secured;                    // password handshake goes at 1 Mbit/s
    if (!group) { f[2] = fast ? 0x2c : 0x3a; f[3] = fast ? 0 : 0x01; }
    wi->xflags = RT2860_TX_NSEQ | (group ? 0 : RT2860_TX_ACK);
    wi->wcid = 0xff;
    wi->len = len | (1 << RT2860_TX_PID_SHIFT);
    bool ht = fast && !group && ni && (ni->ni_flags & IEEE80211_NODE_HT);
    if (ht) wi->phy = RT2860_PHY_HT | mcs | (width ? RT2860_PHY_BW40 : 0) |
        ((ni->ni_htcaps & (width ? IEEE80211_HTCAP_SGI40 : IEEE80211_HTCAP_SGI20)) ? RT2860_PHY_SGI : 0);
    else wi->phy = fast ? (RT2860_PHY_OFDM | 4) : RT2860_PHY_CCK;
    wi->txop = RT2860_TX_TXOP_BACKOFF;

    volatile struct rt2860_txd *d = &txq[5].txd[txIdx];
    d->sdp0 = txAddr[txIdx];
    d->sdp1 = 0;
    d->sdl1 = 0;
    d->sdl0 = (sizeof(*wi) + len + pad) | RT2860_TX_LS0;
    d->flags = RT2860_TX_QSEL_MGMT;
    __sync_synchronize();
    txIdx = (txIdx + 1) % NTXBUF;
    RAL_WRITE(&hw, RT2860_TX_CTX_IDX(5), txIdx);
    if (data) txData++; else txMgmt++;
}

// Step the MCS down when the router misses frames, up when it gets nearly all.
void ItlRt3290::adaptRate(bool ok) {
    if (ok) rateOk++; else rateFail++;
    if (rateOk + rateFail < 20) return;
    if (rateFail > 4 && mcs > 0) mcs--;
    else if (rateFail <= 1 && mcs < 7) mcs++;
    rateOk = rateFail = 0;
}

void ItlRt3290::transmit() {
    struct _ifnet *ifp = &com.ic_if;
    if (!running || inTx) return;
    inTx = true;
    while (!txFull()) {
        struct ieee80211_node *ni = NULL;
        mbuf_t m = mq_dequeue(&com.ic_mgtq);        // join messages first
        if (m) {
            ni = (struct ieee80211_node *)mbuf_pkthdr_rcvif(m);
        } else {
            if (com.ic_xflags & IEEE80211_F_TX_MGMT_ONLY) break;
            m = ifq_dequeue(&ifp->if_snd);
            if (!m) break;
            // macOS may switch to a private address: follow it and join again.
            uint8_t src[6];
            if (!mbuf_copydata(m, 6, 6, src) && !(src[0] & 1) && memcmp(src, hwAddr, 6)) {
                memcpy(com.ic_myaddr, src, 6);
                writeAddresses(false);
                mbuf_freem(m);
                pci->setProperty("RT3290-Address", "changed");
                ieee80211_new_state(&com, IEEE80211_S_SCAN, -1);
                break;
            }
            m = ieee80211_encap(ifp, m, &ni);
            if (!m) continue;
        }
        sendFrame(m, ni);
        if (ni) ieee80211_release_node(&com, ni);
    }
    inTx = false;
}

IOReturn ItlRt3290::txAction(OSObject *, void *self, void *, void *, void *) {
    ((ItlRt3290 *)self)->transmit();
    return kIOReturnSuccess;
}

void ItlRt3290::startTx(struct _ifnet *ifp) {
    ItlRt3290 *self = (ItlRt3290 *)ifp->if_softc;
    self->getMainCommandGate()->runAction(txAction, self);
}

void ItlRt3290::report() {
    pci->setProperty("RT3290-MCS", mcs, 32);
    pci->setProperty("RT3290-Width", width ? "40" : "20");
    pci->setProperty("RT3290-HT", com.ic_bss && (com.ic_bss->ni_flags & IEEE80211_NODE_HT) ? "yes" : "no");
    pci->setProperty("RT3290-Frames", frames, 32);
    pci->setProperty("RT3290-TxMgmt", txMgmt, 32);
    pci->setProperty("RT3290-TxData", txData, 32);
    pci->setProperty("RT3290-RxMgmt", rxMgmt, 32);
    pci->setProperty("RT3290-RxData", rxData, 32);
    pci->setProperty("RT3290-RxLocked", rxLocked, 32);
    pci->setProperty("RT3290-Delivered", delivered, 32);
    pci->setProperty("RT3290-DecryptErrors", com.ic_stats.is_ccmp_dec_errs, 32);
    pci->setProperty("RT3290-Replays", com.ic_stats.is_ccmp_replays, 32);
    pci->setProperty("RT3290-TxLocked", txLocked, 32);
    pci->setProperty("RT3290-TxAcked", txAcked, 32);
    pci->setProperty("RT3290-TxFailed", txFailed, 32);
    pci->setProperty("RT3290-EncryptFail", encryptFail, 32);
    pci->setProperty("RT3290-Interface", com.ic_if.iface ? "set" : "missing");
}

void ItlRt3290::receive() {
    struct ieee80211com *ic = &com;
    struct _ifnet *ifp = &ic->ic_if;
    struct mbuf_list ml = MBUF_LIST_INITIALIZER();

    for (int guard = 0; guard < RT2860_RX_RING_COUNT; guard++) {
        volatile struct rt2860_rxd *d = &rxq.rxd[rxq.cur];
        __sync_synchronize();
        if (!(d->sdl0 & RT2860_RX_DDONE)) break;

        const uint8_t *b = (const uint8_t *)rxq.slot[rxq.cur].buf->getBytesNoCopy();
        const struct rt2860_rxwi *wi = (const struct rt2860_rxwi *)b;
        unsigned len = wi->len & 0xfff;
        const uint8_t *f = b + sizeof(*wi);
        if (len >= sizeof(struct ieee80211_frame) && len <= RT2860_RX_BUF_SIZE - sizeof(*wi) - 2) {
            int type = f[0] & IEEE80211_FC0_TYPE_MASK;
            bool mine = !memcmp(f + 4, ic->ic_myaddr, 6), group = f[4] & 1;
            bool beacon = f[0] == 0x80 || f[0] == 0x50;
            bool want = (type == IEEE80211_FC0_TYPE_MGT && (beacon || mine || group)) ||
                        (type == IEEE80211_FC0_TYPE_DATA && (mine || group) && ic->ic_bss &&
                         ic->ic_state >= IEEE80211_S_ASSOC && !memcmp(f + 10, ic->ic_bss->ni_bssid, 6));
            unsigned hl = (type == IEEE80211_FC0_TYPE_DATA && (f[0] & 0x80)) ? 26 : 24;
            unsigned pad = (hl == 26 && (d->flags & RT2860_RX_L2PAD)) ? 2 : 0;
            mbuf_t m = (want && len >= hl) ? getController()->allocatePacket(len) : NULL;
            if (m && !mbuf_copyback(m, 0, hl, f, MBUF_DONTWAIT) &&
                !mbuf_copyback(m, hl, len - hl, f + hl + pad, MBUF_DONTWAIT)) {
                mbuf_setlen(m, len);
                mbuf_pkthdr_setlen(m, len);
                const struct ieee80211_frame *wh = (const struct ieee80211_frame *)mbuf_data(m);
                struct ieee80211_node *ni = ieee80211_find_rxnode(ic, wh);
                struct ieee80211_rxinfo rxi;
                bzero(&rxi, sizeof(rxi));
                rxi.rxi_rssi = -12 - hw.lna[0] - wi->rssi[0];
                rxi.rxi_chan = curChan;
                if (type == IEEE80211_FC0_TYPE_DATA && (f[1] & IEEE80211_FC1_PROTECTED)) rxLocked++;
                ieee80211_inputm(ifp, m, ni, &rxi, &ml);
                ieee80211_release_node(ic, ni);
                frames++;
                if (type == IEEE80211_FC0_TYPE_DATA) rxData++;
                else if (!beacon) rxMgmt++;
            } else if (m) {
                mbuf_freem(m);
            }
        }
        d->sdl0 = RT2860_RX_BUF_SIZE;
        __sync_synchronize();
        RAL_WRITE(&hw, RT2860_RX_CALC_IDX, rxq.cur);
        rxq.cur = (rxq.cur + 1) % RT2860_RX_RING_COUNT;
    }
    delivered += ml_len(&ml);
    if_input(ifp, &ml);
}

void ItlRt3290::poll(IOTimerEventSource *src) {
    if (!running) return;
    receive();
    transmit();
    for (int i = 0; i < 16; i++) {          // did the router acknowledge what we sent?
        uint32_t st = RAL_READ(&hw, RT2860_TX_STAT_FIFO);
        if (!(st & RT2860_TXQ_VLD)) break;
        bool ok = st & RT2860_TXQ_OK;
        if (ok) txAcked++; else txFailed++;
        if (com.ic_state == IEEE80211_S_RUN) adaptRate(ok);
    }
    if (com.ic_state == IEEE80211_S_RUN && com.ic_bss) {
        // Use 40 MHz only while the router says it is using it.
        uint8_t sec = com.ic_bss->ni_htop0 & 0x03;
        setWidth((com.ic_bss->ni_flags & IEEE80211_NODE_HT) && (sec == 1 || sec == 3) ? sec : 0);
    }
    if (++pollCount % 200 == 0) report();
    if (com.ic_state == IEEE80211_S_SCAN && --scanTicks <= 0) {
        scanTicks = SCAN_TICKS;
        ieee80211_next_scan(&com.ic_if);
    }
    src->setTimeoutMS(com.ic_state == IEEE80211_S_RUN ? 1 : 5);
}
