/* SPDX-License-Identifier: GPL-2.0-only */
/* Loudspeaker of the Nokia 2660 Flip: RAM -> AP DMA -> VBC -> SC2720 codec -> external amplifier.
 * Register order follows ums9117-audio.c by maxmaster55 (GPL-2.0-only, github.com/maxmaster55/ums9117-linux), which replays the stock firmware.
 * Nokia's codec_ext_pa_ctl uses GPIO 114 and codec_ext_HACpa_ctl GPIO 83, each with one short pulse, then high.
 * "gain" word: bits 0-3 gain code, 4-7 edges (0 = 3), 8 = feed from the headphone output, 9 = GPIO 83. */
#include <stdio.h>
#include <stdint.h>
#include "syscode.h"
#include "sound.h"

#define R(a) (*(volatile uint32_t*)(a))
#define APB 0x402e0000
#define AHB 0x20e00000
#define VBC 0x40020000
#define AUD 0x40000000
#define DMA 0x20100000
#define CHN(n) (DMA + 0x1000 + (n) * 0x40)
#define REQ(r) (DMA + 0x2000 + ((r) - 1) * 4)
#define ANA(x) (0x40608700 + (x))
#define CLK 0x402d0258
#define XTL 0x40608de8	/* bit 8: 26 MHz to the analog audio clocks */
#define ACTL 0x40608e08	/* bit 3: audio interface TX inverted */
#define ET2 0x40608834	/* bits 3:0: DAC mixers */

static uint32_t t_start, t_len;
static uint8_t on, hp, pa_pin = 114;

static void mm(uint32_t a, uint32_t clr, uint32_t set) { R(a) = (R(a) & ~clr) | set; }
static void ad(uint32_t a, uint32_t clr, uint32_t set) { adi_write(a, (adi_read(a) & ~clr) | set); }
static void adp(uint32_t a, uint32_t bit) { ad(a, 0, bit); ad(a, bit, 0); }

static void pin(unsigned off, int v) {
	uint32_t a = 0x40280000 + ((pa_pin >> 4) << 7) + off, b = 1u << (pa_pin & 15);
	mm(a, b, v ? b : 0);
}

static void amp(int en, int edges) {
	int i;
	pin(4, 1); pin(8, 1); pin(0x28, 0);
	pin(0, 0);
	sys_wait_ms(2);
	if (!en) return;
	for (i = 0; i < edges; i++) { pin(0, !(i & 1)); sys_wait_us(2); }	/* odd: ends high */
}

/* What the stock system has already done before anyone plays a sound (fplinux: prepare_clocks, clk-sc2720). */
static void clocks_on(void) {
	printf("SOUND before: xtl=%04x actl=%04x et2=%04x clk=%lx %lx %lx %lx matrix=%lx\n", (int)adi_read(XTL), (int)adi_read(ACTL),
			(int)adi_read(ET2), R(CLK), R(CLK + 4), R(CLK + 8), R(CLK + 12), R(0x402a0004));
	ad(XTL, 0, 0x100);
	mm(CLK, 1, 0); mm(CLK + 4, 3, 0); mm(CLK + 8, 1, 0); mm(CLK + 12, 0x10000, 0);
	sys_wait_ms(3);
}

static void vbc_open(void) {
	R(APB + 0x2020) = 0xc0000;	/* the AP drives the VBC */
	R(APB + 0x1000) = 0x80000;
	R(APB + 0x1008) = 0x100000; sys_wait_us(10); R(APB + 0x2008) = 0x100000;
	mm(VBC + 0x3c, 0x1c7, 0);
	mm(VBC + 0xc8, 0, 2); mm(VBC + 0xc8, 0, 1);
	mm(VBC + 0x00, 0, 1); mm(VBC + 0x00, 0, 2);
	mm(VBC + 0x38, 3, 0); mm(VBC + 0x3c, 0x100000, 0);
	mm(VBC + 0xe4, 0x3ffff, 80 << 9 | 160);
	mm(VBC + 0xc8, 0, 0x20); mm(VBC + 0xc8, 0, 0x10);
	mm(VBC + 0x80, 0xf, 0); mm(VBC + 0x3c, 0x40000, 0); mm(VBC + 0x38, 0x30, 0);
	mm(VBC + 0xec, 0x3ffff, 80 << 9 | 160);
	mm(VBC + 0x40, 0xf, 0); mm(VBC + 0x3c, 7, 0);
	mm(VBC + 0x18, 0, 1); mm(VBC + 0x18, 0, 2);
}

static int sts2_wait(unsigned bits, int tries, int ms) {
	while (tries--) {
		if ((adi_read(ANA(0x64)) & bits) == bits) return 1;
		sys_wait_ms(ms);
	}
	return 0;
}

/* Headphone output with DC calibration, as in uaud_hp_on(). */
static void hp_on(unsigned gain) {
	uint32_t c2, c3; int cal, chg = -1;
	ad(ANA(0x2c), 0, 0xf000); ad(ANA(0x2c), 0xff, gain << 4 | gain);
	sys_wait_ms(80);
	ad(ANA(0x24), 0, 0x10); ad(ANA(0x24), 0, 8); ad(ANA(0x24), 0, 4);
	ad(ANA(0x24), 0, 0x400); ad(ANA(0x24), 0, 0x100); sys_wait_ms(1);
	ad(ANA(0x24), 0x400, 0); ad(ANA(0x24), 0x100, 0);
	ad(ANA(0x24), 0, 0x200); ad(ANA(0x24), 0, 0x80);
	ad(ANA(0x24), 0, 0x1000); ad(ANA(0x24), 0, 0x800);
	ad(ANA(0x28), 0, 0x200); ad(ANA(0x28), 0, 0x100);
	adp(ANA(0x18), 0x400); adp(ANA(0x3c), 0x20); adp(ANA(0x3c), 1);
	c2 = adi_read(ANA(0x24)); c3 = adi_read(ANA(0x28));
	ad(ANA(0x24), 0xffff, 0); ad(ANA(0x28), 0x1380, 0); ad(ANA(0x64), 0xffff, 0);
	ad(ANA(0x64), 0, 0x2000); ad(ANA(0x5c), 0, 1); sys_wait_ms(1); ad(ANA(0x5c), 1, 0);
	sys_wait_ms(70);
	ad(ANA(0x24), 0, 4); ad(ANA(0x64), 0, 0x2000); ad(ANA(0x64), 0, 0x4000);
	adi_write(ANA(0x4c), 0xffff); adi_write(ANA(0x54), 0x4cd8);
	adi_write(ANA(0x58), 0x2e6c); adi_write(ANA(0x5c), 0xa820);
	sys_wait_ms(2);
	ad(ANA(0x64), 0x8000, 0); ad(ANA(0x64), 0, 0x8000); adi_write(ANA(0x64), 0xe000);
	cal = sts2_wait(0x1400, 20, 15);
	ad(ANA(0x24), 0xffff, 0);
	if (sts2_wait(0x400, 20, 5)) {
		ad(ANA(0x64), 0, 0x100); ad(ANA(0x64), 0, 0x80); ad(ANA(0x64), 0, 0x40);
		sys_wait_ms(2); ad(ANA(0x64), 0, 0x200);
		chg = sts2_wait(0x30, 30, 20);
	}
	adi_write(ANA(0x24), c2); adi_write(ANA(0x28), c3);
	printf("SOUND headphone route, cal=%d charge=%d sts2=%04x\n", cal, chg, adi_read(ANA(0x64)));
}

static void hp_off(void) {
	ad(ANA(0x28), 0x300, 0); ad(ANA(0x2c), 0, 0xff); ad(ANA(0x24), 0x1a9c, 0);
}

/* The part playback and recording share. */
static void codec_common(unsigned rc) {
	ad(0x40608c08, 0, 0x10);
	ad(0x40608c14, 0, 0x3100); ad(0x40608c14, 0x3100, 0);
	R(APB + 0x1008) = 0xc0000; sys_wait_us(10); R(APB + 0x2008) = 0xc0000;
	sys_wait_ms(5);
	R(APB + 0x1000) = 0x60000;
	mm(AUD + 0x14, 0, 8); mm(AUD + 0x0c, 0xf, rc);
	mm(AUD + 0x00, 0xc0, 0); mm(AUD + 0x08, 0x5f8a, 0x180);	/* 24-bit link */
	mm(AUD + 0x0c, 0x3f0, 11 << 4); mm(AUD + 0x0c, 0x3c00, 0);
	mm(AUD + 0x0c, 0xc000, 0);	/* undo the mute from the last stop */
	R(AUD + 0x10) = 0x100; R(AUD + 0x14) = 8;
	/* VB supplies the output drivers; stock turns it on at boot for jack detection */
	ad(0x40608838, 0, 4); ad(ANA(0x3c), 0, 2); ad(ANA(0x3c), 0, 0x40);
	ad(ANA(0), 0x58, 0x48); ad(ANA(0), 0x2000, 0); ad(ANA(0), 0, 0x8000);
	sys_wait_ms(2);
	ad(ANA(0x18), 0, 0x4000); ad(ANA(0x18), 0, 0x1000); adp(ANA(0x18), 0x400);
	ad(ANA(0x18), 0, 0x200); ad(ANA(0x18), 0, 0x100);
	ad(ANA(0x3c), 0, 0x40); adp(ANA(0x3c), 0x20); adp(ANA(0x3c), 1);
	ad(ANA(0x7c), 0xff, 0x0d);
	ad(0x40608838, 0, 0x10); ad(0x40608838, 0, 2); ad(0x40608838, 0, 1);
	ad(ANA(0), 0, 0x1000); ad(ANA(0), 0, 0x800); ad(ANA(0), 0, 0x400);
	ad(ANA(0), 4, 0); ad(ANA(0x20), 0x3000, 0); ad(ANA(0), 0, 0x2000);
	sys_wait_ms(5);
	ad(ANA(0x2c), 0, 0xffff);	/* every output muted and off */
	ad(ANA(0x24), 0x22bf, 0);
	ad(ANA(0x08), 6, 2); ad(ANA(0x28), 0x80, 0);
	ad(0x40608c0c, 0, 3);
	ad(ACTL, 0, 8); ad(ET2, 0xf, 0);
}

static void codec_on(unsigned rc, unsigned gain) {
	codec_common(rc);
	/* DAC */
	mm(AUD + 0x0c, 0xf, rc);
	R(AUD + 0x38) = 0x9999; R(AUD + 0x3c) = 1;
	mm(AUD + 0x00, 0, 1); mm(AUD + 0x00, 0, 4);
	mm(AUD + 0x0c, 0x4000, 0x8000);
	ad(ANA(0x20), 0x38, 0x10); ad(ANA(0x28), 0, 0x1000);
	ad(0x40608830, 0, 4); ad(0x40608830, 0, 0x10);
	ad(ANA(0x04), 7, 2); ad(ANA(0), 0, 4); ad(ANA(0), 0x400, 0);
	if (hp) { hp_on(gain & 15); return; }
	/* line out to the amplifier */
	ad(ANA(0x2c), 0xf000, (gain & 15) << 12);
	ad(ANA(0x24), 0, 0x2000); ad(ANA(0x24), 0, 1);
	ad(ANA(0x20), 7, 2); ad(ANA(0x28), 0, 0x800); ad(ANA(0x0c), 0x380, 0);
	sys_wait_ms(20);
	ad(ANA(0x24), 0, 0x2001);
	sys_wait_ms(10);
	ad(ANA(0x28), 0, 0x40);
}

static void dma_stop(int ch) {
	uint32_t c = CHN(ch); int n;
	if (!(R(c + 8) & 1)) return;
	mm(c, 0, 1);
	for (n = 0; n < 2000 && !(R(c) & 4); n++) sys_wait_us(1);
	mm(c + 8, 1, 0); mm(c, 1, 0);
	mm(c + 0xc, 0, 0x1f000000);
}

static void dma_start(int ch, unsigned req, uint32_t fifo, uint32_t mem, unsigned bytes) {
	uint32_t c = CHN(ch); unsigned r;
	R(AHB + 0x1000) = 0x20;
	for (r = 1; r <= 38; r++) if (R(REQ(r)) == (uint32_t)ch + 1) R(REQ(r)) = 0;
	dma_stop(ch);
	R(REQ(req)) = ch + 1;
	R(c + 0x08) = 0; R(c + 0x08) = 0x3000;
	R(c + 0x10) = mem; R(c + 0x14) = fifo;
	R(c + 0x18) = 0x51300000 | 320; R(c + 0x1c) = 320; R(c + 0x20) = bytes;
	R(c + 0x24) = 2; R(c + 0x34) = 0; R(c + 0x38) = 0; R(c + 0x3c) = 0;
	mm(c + 0x0c, 0, 0x1f000000);
	mm(c + 0x08, 0, 0x01000001);
}

static void power_off(void) {
	ad(0x40608c0c, 3, 0);
	ad(ANA(0x18), 0x5b00, 0); ad(ANA(0x3c), 0x40, 0);
	ad(ANA(0x28), 0x1808, 0); ad(0x40608830, 0x3c, 0); ad(0x40608838, 0x13, 0);
	ad(ANA(0), 0xbc00, 0);
	ad(XTL, 0x100, 0);
	R(APB + 0x1008) = 0x100000; sys_wait_us(10); R(APB + 0x2008) = 0x100000;
	R(APB + 0x2000) = 0x60000;
}

int sound_start(const void *buf, unsigned bytes, unsigned rate, unsigned gain) {
	static const uint16_t rates[] = { 48000, 44100, 32000, 24000, 22050, 16000, 12000, 11025, 9600, 8000 };
	unsigned i;
	sound_stop();
	hp = gain >> 8 & 1; pa_pin = gain >> 9 & 1 ? 83 : 114;
	for (i = 0; i < 10 && rates[i] != rate; i++);
	bytes -= bytes % 320;
	if (i == 10 || !bytes) return 0;
	clean_dcache_range((void*)buf, (char*)buf + bytes);
	clocks_on();
	vbc_open();
	codec_on(i + 1, gain);
	dma_start(0, 30, VBC + 0x1004, (uint32_t)buf, bytes);
	dma_start(1, 29, VBC + 0x1000, (uint32_t)buf, bytes);
	mm(VBC + 0x18, 0, 0x300);	/* DMA requests on */
	sys_wait_ms(10);
	amp(1, gain >> 4 & 15 ? gain >> 4 & 15 : 3);
	t_start = sys_timer_ms(); t_len = bytes / 2 * 1000 / rate + 60;
	on = 1;
	printf("SOUND start way=%03x pin=%d dir=%04x out=%04x %u ms, pmu0=%04x cdc2=%04x cdc3=%04x cdc4=%04x\n", gain, pa_pin,
			R(0x40280008 + ((pa_pin >> 4) << 7)) & 0xffff, R(0x40280000 + ((pa_pin >> 4) << 7)) & 0xffff, t_len,
			adi_read(ANA(0)), adi_read(ANA(0x24)), adi_read(ANA(0x28)), adi_read(ANA(0x2c)));
	return 1;
}

void sound_stop(void) {
	if (!on) return;
	on = 0;
	printf("SOUND stop, dma src=%08x int=%08x vbc=%08x\n", R(CHN(0) + 0x10), R(CHN(0) + 0xc), R(VBC + 0x18));
	printf("SOUND state: aud0=%lx dac=%lx sts=%lx if=%lx vbcst=%lx %lx\n", R(AUD), R(AUD + 0xc), R(AUD + 0x20), R(AUD + 0x4c), R(VBC + 0xbc), R(VBC + 0xc0));
	amp(0, 0);
	if (hp) hp_off();
	ad(ANA(0x28), 0x40, 0); sys_wait_ms(10);
	ad(ANA(0x2c), 0, 0xf000); ad(ANA(0x24), 0x2001, 0);
	mm(AUD + 0x0c, 0, 0xc000); sys_wait_ms(5);
	mm(AUD + 0x00, 5, 0);
	mm(VBC + 0x18, 0x3333, 0);
	dma_stop(0); dma_stop(1);
	power_off();
}

int sound_poll(void) {
	if (on && sys_timer_ms() - t_start >= t_len) sound_stop();
	return on;
}

/* Microphone: 16 kHz, both ADC channels into their own buffers, as in uaud_codec_ad_on(). */
static uint32_t mic_mem[2], mic_len;

static void adc_reset(void) {
	ad(ANA(0x1c), 0, 0x40); sys_wait_ms(1); ad(ANA(0x1c), 0x40, 0);
	ad(ANA(0x1c), 0, 0x10); sys_wait_ms(1); ad(ANA(0x1c), 0x10, 0);
}

static void mic_dma(int ch, unsigned req, uint32_t fifo, uint32_t mem) {
	uint32_t c = CHN(ch); unsigned r;
	R(AHB + 0x1000) = 0x20;
	for (r = 1; r <= 38; r++) if (R(REQ(r)) == (uint32_t)ch + 1) R(REQ(r)) = 0;
	dma_stop(ch);
	R(REQ(req)) = ch + 1;
	R(c + 0x08) = 0; R(c + 0x08) = 0x3000;
	R(c + 0x10) = fifo; R(c + 0x14) = mem;
	R(c + 0x18) = 0x51100000 | 320; R(c + 0x1c) = 320; R(c + 0x20) = mic_len;
	R(c + 0x24) = 0x20000; R(c + 0x34) = 0; R(c + 0x38) = 0; R(c + 0x3c) = 0;
	mm(c + 0x0c, 0, 0x1f000000);
	mm(c + 0x08, 0, 0x01000001);
}

/* bytes: room for each channel, a multiple of 320. gain 0..7. */
void mic_start(void *left, void *right, unsigned bytes, unsigned gain) {
	sound_stop();
	mic_mem[0] = (uint32_t)left; mic_mem[1] = (uint32_t)right; mic_len = bytes;
	clean_invalidate_dcache_range(left, (char*)left + bytes);
	clean_invalidate_dcache_range(right, (char*)right + bytes);
	clocks_on();
	R(APB + 0x2020) = 0x30c0;	/* the AP owns the recording side too */
	vbc_open();
	mm(VBC + 0x18, 3, 0); mm(VBC + 0xc8, 3, 0);	/* no playback */
	codec_common(0);
	mm(AUD + 0x08, 0xa624, 0);
	ad(ANA(0x1c), 0x0c00, 0xf0a0);
	adc_reset();
	ad(ANA(0x18), 0, 0x800); ad(0x40608830, 0, 0x28);
	mm(AUD, 0, 0x0a);
	adc_reset();
	mm(AUD + 0x18, 0xf, 4);		/* 4 x 4000 Hz */
	ad(ANA(0x20), 0xfc0, gain << 9 | gain << 6);
	ad(ANA(4), 7, 2); ad(ANA(0), 4, 0); ad(ANA(0), 0, 0x400); ad(ANA(8), 0, 0x1e0);
	ad(ANA(0x28), 0, 8);
	sys_wait_ms(60);		/* let the bias settle */
	R(VBC) = 0x10; R(VBC) = 0x20;	/* empty both FIFOs */
	mic_dma(2, 32, VBC + 0x1014, mic_mem[0]);
	mic_dma(3, 31, VBC + 0x1010, mic_mem[1]);
	mm(VBC + 0x18, 0, 0x30); mm(VBC + 0x18, 0, 0x3000);
	printf("MIC on, pmu0=%04x cdc0=%04x cdc3=%04x aud=%lx adfifo=%lx vbc=%lx %lx\n", (int)adi_read(ANA(0)), (int)adi_read(ANA(0x1c)),
			(int)adi_read(ANA(0x28)), R(AUD), R(AUD + 0x44), R(VBC + 0xd4), R(VBC + 0xd8));
}

/* Returns the bytes recorded in each channel. */
unsigned mic_stop(void) {
	unsigned a, b;
	mm(VBC + 0x18, 0x3030, 0);
	dma_stop(2); dma_stop(3);
	a = R(CHN(2) + 0x14) - mic_mem[0]; b = R(CHN(3) + 0x14) - mic_mem[1];
	printf("MIC off, dma %u %u int=%lx vbc=%lx\n", a, b, R(CHN(2) + 0xc), R(VBC + 0xd4));
	mm(AUD, 0x0a, 0);
	ad(ANA(0x1c), 0xf0a0, 0);
	mm(VBC + 0xc8, 0x33, 0);
	power_off();
	/* drop anything the CPU guessed at while the DMA was writing */
	clean_invalidate_dcache_range((void*)mic_mem[0], (char*)mic_mem[0] + mic_len);
	clean_invalidate_dcache_range((void*)mic_mem[1], (char*)mic_mem[1] + mic_len);
	if (a > mic_len) a = R(CHN(2) + 0xc) & 0x400 ? mic_len : 0;
	return a & ~1;
}
