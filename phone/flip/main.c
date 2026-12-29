/* Flip terminal for the Nokia 2660 Flip (TA-1480).
 * The Mac draws both screens; this shows them and reports keys and sensors.
 * Runs from RAM only. Files are served by libc_server from its folder. */
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include "syscode.h"
#include "sound.h"

void sys_lcd_show(int back, void *fb, int reinit);
int sys_gpio_bank(unsigned bank);
int eic_read(void);
void eic_mask_or(unsigned val);
int keypad_read_pb(void);
void chain_exec(uint32_t entry) __attribute__((noreturn));
extern char __image_start[];

#define TORCH_REG 0x40608df4
#define VIBR_REG 0x40608e00
#define INSIDE_BYTES (240 * 320 * 2)
#define OUTSIDE_BYTES (128 * 160 * 2)
#define SOUND_MAX (4 << 20)
#define APP_MAX (1 << 20)
#define MIC_MAX (320 * 6000)	/* 60 s at 16 kHz */

/* little endian, written by the Mac with an atomic rename */
typedef struct {
	char magic[4];		/* "FLP1" */
	uint16_t seq_in, seq_out;
	uint8_t light_in, light_out;	/* 0..100 */
	uint8_t torch;		/* 0 = off, 1..16 */
	uint8_t vib_seq, vib_10ms;
	uint8_t flags;		/* 1 = re-init panel on every switch, 2 = quit, 4 = green records the phone's mic */
	uint8_t app_seq, snd_seq;	/* new version ready, new sound ready */
} state_t;

void lcd_appinit(void) {
	struct sys_display *disp = &sys_data.display;
	disp->w2 = disp->w1;
	disp->h2 = disp->h1;
}

void keytrn_init(void) {
	uint8_t keymap[64];
	int i;
	sys_getkeymap(keymap);
	for (i = 0; i < 64; i++)
		sys_data.keytrn[0][i] = sys_data.keytrn[1][i] = keymap[i];
}

static void *alloc32(size_t n) {
	uint8_t *p = malloc(n + 31);
	if (!p) { printf("ERR no memory\n"); exit(1); }
	p += -(intptr_t)p & 31;
	memset(p, 0, n);
	return p;
}

static int load(const char *name, void *dst, size_t n) {
	FILE *f = fopen(name, "rb");
	size_t got;
	if (!f) return 0;
	got = fread(dst, 1, n, f);
	fclose(f);
	return got == n;
}

/* sound.pcm: "PCM1", rate, bytes, gain, then mono S16. No data = stop. */
static void play(uint8_t *buf) {
	uint32_t h[4];
	FILE *f = fopen("sound.pcm", "rb");
	unsigned n = 0;
	sound_stop();
	if (!f) return;
	if (fread(h, 1, 16, f) == 16 && h[0] == 0x314d4350 && h[2] && h[2] <= SOUND_MAX)
		n = fread(buf, 1, h[2], f);
	fclose(f);
	if (!n) return;
	if (n != h[2] || !sound_start(buf, n, h[1], h[3])) printf("SOUND bad file\n");
}

/* mic.pcm: mono S16 at 16 kHz, from the louder channel. */
static void mic_save(int16_t *l, int16_t *r) {
	unsigned n = mic_stop() / 2, i;
	uint64_t e[2] = { 0, 0 };
	int peak[2] = { 0, 0 }, c, v;
	long sum;
	FILE *f;
	for (c = 0; c < 2; c++) {
		int16_t *p = c ? r : l;
		for (sum = 0, i = 0; i < n; i++) sum += p[i] >> 4;
		sum = n ? sum / (long)n * 16 : 0;
		for (i = 0; i < n; i++) {
			v = p[i] - sum;
			if (v < 0) v = -v;
			if (v > peak[c]) peak[c] = v;
			e[c] += (uint32_t)(v >> 4) * (v >> 4);
		}
	}
	c = e[1] > e[0];
	f = fopen("mic.pcm", "wb");
	if (f) { fwrite(c ? r : l, 1, n * 2, f); fclose(f); }
	printf("MIC done %u %d peak %d %d\n", f ? n * 2 : 0, c, peak[0], peak[1]);
}

/* app.bin: "APP1", bytes, sum of 32-bit words, 0, then the new version. */
static void update(void) {
	uint32_t h[4], sum = 0, i;
	uint32_t slot = (uint32_t)__image_start < 0x81000000 ? 0x82000000 : 0x80100000;
	FILE *f = fopen("app.bin", "rb");
	size_t n = 0;
	if (!f) { printf("UPDATE no file\n"); return; }
	if (fread(h, 1, 16, f) == 16 && h[0] == 0x31505041 && h[1] <= APP_MAX && !(h[1] & 3))
		n = fread((void*)slot, 1, h[1], f);
	else h[1] = 0;
	fclose(f);
	for (i = 0; i < n / 4; i++) sum += ((uint32_t*)slot)[i];
	if (!n || n != h[1] || sum != h[2] || *(uint32_t*)slot != 0x42544844) {
		printf("UPDATE refused, bad file\n"); return;
	}
	printf("UPDATE starting %u bytes at %08x\n", (unsigned)n, slot);
	fflush(stdout);
	*(volatile uint32_t*)0x80008000 = 0x464c4950;
	chain_exec(slot + 0x200);
}

static void set_lights(unsigned in, unsigned out) {
	int i;
	if (in > 100) in = 100;
	if (out > 100) out = 100;
	for (i = 0; i < 3; i++) sys_data.bl_extra[i] = (0x19 * in + 50) / 100;
	sys_data.bl_extra[3] = (0x2d * out + 50) / 100;
	sys_brightness(100);
}

static void set_torch(unsigned level) {
	uint32_t v = adi_read(TORCH_REG) & ~0x800f;
	if (level > 16) level = 16;
	if (level) v |= 0x8000 | (level - 1);
	adi_write(TORCH_REG, v);
}

static void set_vibrate(int on) {
	uint32_t v = adi_read(VIBR_REG);
	adi_write(VIBR_REG, on ? v & ~0x307 : v | 0x300);
}

int main(int argc, char **argv) {
	uint16_t *fb_in = alloc32(INSIDE_BYTES), *fb_out = alloc32(OUTSIDE_BYTES);
	uint8_t *snd = alloc32(SOUND_MAX);
	int16_t *mic_l = alloc32(MIC_MAX), *mic_r = alloc32(MIC_MAX);
	int rec = 0;
	state_t st, old;
	int bank[8], count[128], i, eic, red = 0, first = 1, vib_on = 0;
	uint32_t vib_end = 0, last_poll = 0, now;
	(void)argc; (void)argv;

	memset(&old, 0, sizeof(old));
	memset(count, 0, sizeof(count));
	set_torch(0);
	set_vibrate(0);
	eic_mask_or(0xffff);
	for (i = 0; i < 8; i++) bank[i] = sys_gpio_bank(i);
	eic = eic_read();
	printf("READY v3 at %08x lcd=%dx%d eic=%04x\n", (unsigned)__image_start, sys_data.display.w1, sys_data.display.h1, eic);
	for (i = 0; i < 8; i++) printf("BANK %d %04x\n", i, bank[i]);
	fflush(stdout);

	for (;;) {
		int key, type, any = 0;

		while ((type = sys_event(&key)) != EVENT_END) {
			printf("KEY %s %02x\n", type == EVENT_KEYDOWN ? "down" : "up", key);
			any = 1;
			if (key != 1) continue;
			if (type == EVENT_KEYDOWN && !rec && !first && (old.flags & 4)) {
				fflush(stdout);
				mic_start(mic_l, mic_r, MIC_MAX, old.flags >> 4 & 7);
				rec = 1;
			} else if (type != EVENT_KEYDOWN && rec) {
				sys_wait_ms(200);	/* the end of the last word */
				rec = 0; mic_save(mic_l, mic_r);
			}
		}
		i = keypad_read_pb();
		if (i != red) {
			red = i; any = 1;
			printf("KEY %s ff\n", red ? "down" : "up");
		}
		i = eic_read();
		if ((i ^ eic) & ~2) {
			if (count[0] < 40) { count[0]++; printf("EIC %04x %04x\n", eic, i); any = 1; }
		}
		eic = i;
		for (i = 0; i < 8; i++) {
			int j, v = sys_gpio_bank(i), d = v ^ bank[i];
			bank[i] = v;
			for (j = 0; d >> j; j++) {
				int id = i * 16 + j;
				/* 0x28 and 0x5f are ours: they pick the screen */
				if (!(d >> j & 1) || id == 0x28 || id == 0x5f) continue;
				if (id != 0x2d && count[id] >= 40) continue;
				count[id]++; any = 1;
				printf("GPIO %02x %d\n", id, v >> j & 1);
			}
		}
		if (any) fflush(stdout);

		sound_poll();
		now = sys_timer_ms();
		if (vib_on && (int32_t)(now - vib_end) >= 0) { set_vibrate(0); vib_on = 0; }
		if (now - last_poll < 25) { sys_wait_ms(2); continue; }
		last_poll = now;

		if (!load("flip.state", &st, sizeof(st)) || memcmp(st.magic, "FLP1", 4)) continue;
		if (st.flags & 2) break;
		if (first || st.seq_in != old.seq_in) {
			if (load("inside.565", fb_in, INSIDE_BYTES)) {
				sys_lcd_show(0, fb_in, st.flags & 1);
				printf("SHOWN in %u %u ms\n", st.seq_in, sys_timer_ms() - now);
			} else st.seq_in = old.seq_in;
		}
		if (first || st.seq_out != old.seq_out) {
			uint32_t t = sys_timer_ms();
			if (load("outside.565", fb_out, OUTSIDE_BYTES)) {
				sys_lcd_show(1, fb_out, st.flags & 1);
				printf("SHOWN out %u %u ms\n", st.seq_out, sys_timer_ms() - t);
			} else st.seq_out = old.seq_out;
		}
		if (first || st.light_in != old.light_in || st.light_out != old.light_out)
			set_lights(st.light_in, st.light_out);
		if (first || st.torch != old.torch) set_torch(st.torch);
		if (!first && st.vib_seq != old.vib_seq && st.vib_10ms) {
			set_vibrate(1); vib_on = 1;
			vib_end = sys_timer_ms() + st.vib_10ms * 10;
		}
		if (!first && st.snd_seq != old.snd_seq && !rec) play(snd);
		if (!first && st.app_seq != old.app_seq && !rec) {
			sound_stop(); set_torch(0); set_vibrate(0);
			update();
		}
		old = st; first = 0;
		fflush(stdout);
	}
	sound_stop();
	set_torch(0);
	set_vibrate(0);
	printf("BYE\n");
	return 0;
}
