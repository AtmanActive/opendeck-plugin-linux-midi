/*
 * Action instances and their behaviour.
 *
 * Every key that carries our action is an "instance", identified by the
 * OpenDeck context string. Instances stay in memory after willDisappear
 * (profile/page switch) so they keep following MIDI feedback and show the
 * right state when they come back.
 *
 * Settings, as written by the property inspector:
 *   inputPort / outputPort : { "addr": "14:0", "client": "...", "name": "..." }
 *   buttonType : "mute" | "mcu" (Mackie Control Transport)
 *   behaviour  : depends on buttonType. mcu: "default". mute:
 *                "toggle" - press flips the state and sends On or Off
 *                "single" - press flips the state and always sends On;
 *                an incoming On flips it too (Off is unused)
 *   icon       : "speaker" | "microphone" | "headphones" | "keyboard" |
 *                "drums" | "guitar" | "tape", or for mcu "mcu-<button>"
 *   mcuButton  : mcu only: "play", "stop", ... (see MCU_BUTTONS)
 *   channel    : 1..16
 *   eventType  : "cc" | "note" | "pc" | "pb"
 *   number     : controller or note number (cc, note)
 *   onValue    : value meaning "on"  (CC value, note velocity, program, bend)
 *   offValue   : value meaning "off" (velocity 0 sends Note Off)
 *   inverted   : false -> MIDI "on" shows as muted; true -> as unmuted
 *   (channel .. inverted apply to mute only; mcu is fixed by the protocol)
 *
 * Key states (manifest): 0 = unmuted, 1 = muted. For mcu: 0 = LED off,
 * 1 = LED on or blinking.
 */
#include "plugin.h"
#include "log.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum button_type { BT_MUTE = 0, BT_MCU, BT_COUNT };
/* Behaviours, each valid for one button type. The first one listed for a
 * type is its default. */
enum behaviour { BH_MUTE_TOGGLE = 0, BH_MUTE_SINGLE, BH_MCU_DEFAULT, BH_COUNT };

/* Mackie Control buttons: a press is Note On (channel 1) at velocity 127,
 * a release the same note at velocity 0. The host lights the button by
 * sending the note back: 127 on, 1 blinking, 0 off. */
static const struct {
	const char *name;
	int note;
} MCU_BUTTONS[] = {
	{ "marker", 84 }, { "nudge", 85 }, { "cycle", 86 }, { "drop", 87 },
	{ "replace", 88 }, { "click", 89 }, { "solo", 90 }, { "rewind", 91 },
	{ "forward", 92 }, { "stop", 93 }, { "play", 94 }, { "record", 95 },
	{ "up", 96 }, { "down", 97 }, { "left", 98 }, { "right", 99 },
	{ "zoom", 100 }, { "scrub", 101 },
};
#define NMCU (int)(sizeof MCU_BUTTONS / sizeof *MCU_BUTTONS)
#define MCU_DEFAULT 10 /* play */

/* Built-in key images, per key state (0 = unmuted / LED off, 1 = muted /
 * LED on), relative to the plugin folder without extension. The first is
 * the manifest default. */
#define MCU_ICON(n) { "mcu-" n, { "icons/mcu-" n "-off", "icons/mcu-" n "-on" } }
static const struct {
	const char *name;
	const char *img[2];
} ICONS[] = {
	{ "speaker", { "icons/unmuted", "icons/muted" } },
	{ "microphone", { "icons/microphone-unmuted", "icons/microphone-muted" } },
	{ "headphones", { "icons/headphones-unmuted", "icons/headphones-muted" } },
	{ "keyboard", { "icons/keyboard-unmuted", "icons/keyboard-muted" } },
	{ "drums", { "icons/drums-unmuted", "icons/drums-muted" } },
	{ "guitar", { "icons/guitar-unmuted", "icons/guitar-muted" } },
	{ "tape", { "icons/tape-unmuted", "icons/tape-muted" } },
	MCU_ICON("marker"), MCU_ICON("nudge"), MCU_ICON("cycle"), MCU_ICON("drop"),
	MCU_ICON("replace"), MCU_ICON("click"), MCU_ICON("solo"), MCU_ICON("rewind"),
	MCU_ICON("forward"), MCU_ICON("stop"), MCU_ICON("play"), MCU_ICON("record"),
	MCU_ICON("up"), MCU_ICON("down"), MCU_ICON("left"), MCU_ICON("right"),
	MCU_ICON("zoom"), MCU_ICON("scrub"),
};
#define NICONS (int)(sizeof ICONS / sizeof *ICONS)

typedef struct {
	int cfg_addr;     /* address saved in the settings, -1 if none */
	char client[64];
	char name[64];
	int addr;         /* resolved current address, -1 if not present */
} port_ref;

typedef struct {
	char *context;
	int visible;

	/* settings */
	port_ref in, out;
	int btype;
	int behaviour; /* enum behaviour */
	int icon;      /* index into ICONS, -1 before the first settings */
	int channel; /* 0..15 */
	int kind;    /* enum midi_kind */
	int number;
	int on_val, off_val;
	int inverted;

	/* runtime */
	int midi_on; /* last known MIDI-side state: -1 unknown, 0 off, 1 on */
	int shown;   /* key state OpenDeck currently displays, -1 unknown */
} inst;

static ws_t *g_ws;
static midi_t *g_midi;
static inst **g_inst;
static size_t g_ninst, g_cap;
static char *g_pi_context; /* instance whose property inspector is open */
static sb_t g_out;         /* reused for every outgoing message */

/* ------------------------------------------------------------------ */
/* outgoing messages                                                    */

static void send_out(void)
{
	if (ws_send_text(g_ws, g_out.buf, g_out.len))
		LOG_ERR("websocket send failed");
}

static void begin_event(const char *event, const char *context)
{
	sb_reset(&g_out);
	sb_puts(&g_out, "{\"event\":");
	sb_jstr(&g_out, event);
	sb_puts(&g_out, ",\"context\":");
	sb_jstr(&g_out, context);
}

static void send_state(inst *in, int state)
{
	begin_event("setState", in->context);
	sb_puts(&g_out, ",\"payload\":{\"state\":");
	sb_int(&g_out, state);
	sb_puts(&g_out, "}}");
	send_out();
	in->shown = state;
}

/* Point both key states at the chosen built-in image. OpenDeck saves the
 * images with the profile, so this is sent only when the choice changes. */
static void send_images(inst *in)
{
	for (int st = 0; st < 2; st++) {
		begin_event("setImage", in->context);
		sb_puts(&g_out, ",\"payload\":{\"image\":");
		sb_jstr(&g_out, ICONS[in->icon].img[st]);
		sb_puts(&g_out, ",\"state\":");
		sb_int(&g_out, st);
		sb_puts(&g_out, "}}");
		send_out();
	}
}

static void send_alert(inst *in)
{
	begin_event("showAlert", in->context);
	sb_putc(&g_out, '}');
	send_out();
}

/* ------------------------------------------------------------------ */
/* instances                                                            */

static inst *find_inst(const char *context)
{
	for (size_t i = 0; i < g_ninst; i++)
		if (!strcmp(g_inst[i]->context, context))
			return g_inst[i];
	return NULL;
}

static inst *new_inst(const char *context)
{
	if (g_ninst == g_cap) {
		size_t nc = g_cap ? g_cap * 2 : 16;
		inst **ni = realloc(g_inst, nc * sizeof *ni);
		if (!ni)
			return NULL;
		g_inst = ni;
		g_cap = nc;
	}
	inst *in = calloc(1, sizeof *in);
	if (!in || !(in->context = strdup(context))) {
		free(in);
		return NULL;
	}
	in->in.cfg_addr = in->in.addr = -1;
	in->out.cfg_addr = in->out.addr = -1;
	in->midi_on = -1;
	in->shown = -1;
	in->icon = -1;
	g_inst[g_ninst++] = in;
	return in;
}

/* ------------------------------------------------------------------ */
/* settings                                                             */

static int clamp(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }

static int kind_max(int kind) { return kind == EV_PB ? 16383 : 127; }

static int parse_addr(const char *s)
{
	int c, p;
	if (!s || sscanf(s, "%d:%d", &c, &p) != 2 || c < 0 || c > 255 || p < 0 || p > 255)
		return -1;
	return ADDR(c, p);
}

static void copy_str(char *dst, size_t cap, const char *src)
{
	snprintf(dst, cap, "%s", src ? src : "");
}

static void parse_port(const jval *v, port_ref *p)
{
	p->cfg_addr = parse_addr(jstr(jget(v, "addr"), NULL));
	copy_str(p->client, sizeof p->client, jstr(jget(v, "client"), ""));
	copy_str(p->name, sizeof p->name, jstr(jget(v, "name"), ""));
}

static void parse_settings(inst *in, const jval *s)
{
	parse_port(jget(s, "inputPort"), &in->in);
	parse_port(jget(s, "outputPort"), &in->out);

	int old_type = in->btype;
	in->btype = strcmp(jstr(jget(s, "buttonType"), "mute"), "mcu") ? BT_MUTE : BT_MCU;
	char def_icon[16] = "speaker";
	int mcu = MCU_DEFAULT;
	if (in->btype == BT_MCU) {
		const char *b = jstr(jget(s, "mcuButton"), "");
		for (int i = 0; i < NMCU; i++)
			if (!strcmp(b, MCU_BUTTONS[i].name))
				mcu = i;
		snprintf(def_icon, sizeof def_icon, "mcu-%s", MCU_BUTTONS[mcu].name);
	}
	const char *icon = jstr(jget(s, "icon"), def_icon);
	int had_icon = in->icon >= 0;
	in->icon = -1;
	for (int i = 0; i < NICONS && in->icon < 0; i++)
		if (!strcmp(icon, ICONS[i].name))
			in->icon = i;
	for (int i = 0; i < NICONS && in->icon < 0; i++)
		if (!strcmp(def_icon, ICONS[i].name))
			in->icon = i;
	if (in->icon < 0)
		in->icon = 0;
	if (had_icon && old_type != in->btype)
		in->midi_on = 0; /* the old state meant something else */

	if (in->btype == BT_MCU) {
		in->behaviour = BH_MCU_DEFAULT;
		in->channel = 0;
		in->kind = EV_NOTE;
		in->number = MCU_BUTTONS[mcu].note;
		in->on_val = 127;
		in->off_val = 0;
		in->inverted = 0;
		return;
	}
	in->behaviour = strcmp(jstr(jget(s, "behaviour"), "toggle"), "single") ? BH_MUTE_TOGGLE : BH_MUTE_SINGLE;
	in->channel = clamp(jint(jget(s, "channel"), 1), 1, 16) - 1;

	const char *k = jstr(jget(s, "eventType"), "cc");
	in->kind = !strcmp(k, "note") ? EV_NOTE : !strcmp(k, "pc") ? EV_PC : !strcmp(k, "pb") ? EV_PB : EV_CC;

	int max = kind_max(in->kind);
	in->number = clamp(jint(jget(s, "number"), 0), 0, 127);
	in->on_val = clamp(jint(jget(s, "onValue"), in->kind == EV_PC ? 1 : max), 0, max);
	in->off_val = clamp(jint(jget(s, "offValue"), 0), 0, max);
	in->inverted = jbool(jget(s, "inverted"), 0);
}

static void resolve(inst *in)
{
	in->in.addr = midi_resolve(g_midi, in->in.cfg_addr, in->in.client, in->in.name, PORT_IN);
	in->out.addr = midi_resolve(g_midi, in->out.cfg_addr, in->out.client, in->out.name, PORT_OUT);
}

/* Subscribe to exactly the set of input ports any instance listens to. */
static void sync_inputs(int force)
{
	int stack[64] = { 0 }, *set = stack; /* runs only on settings/port changes */
	if (g_ninst > 64 && !(set = malloc(g_ninst * sizeof *set)))
		return;
	size_t n = 0;
	for (size_t i = 0; i < g_ninst; i++) {
		int a = g_inst[i]->in.addr;
		if (a < 0)
			continue;
		size_t j = 0;
		while (j < n && set[j] != a)
			j++;
		if (j == n)
			set[n++] = a;
	}
	midi_set_inputs(g_midi, set, n, force);
	if (set != stack)
		free(set);
}

/* ------------------------------------------------------------------ */
/* button behaviour                                                     */

/* Key state for the current MIDI state, or -1 while it is unknown. */
static int display_state(const inst *in)
{
	if (in->midi_on < 0)
		return -1;
	switch (in->btype) {
	case BT_MCU:
		return in->midi_on; /* 1 = LED on */
	case BT_MUTE:
	default:
		return in->midi_on ^ in->inverted; /* 1 = muted */
	}
}

static void refresh_display(inst *in)
{
	int st = display_state(in);
	if (in->visible && st >= 0 && st != in->shown)
		send_state(in, st);
}

/* Map an incoming value onto on (1) / off (0), or -1 to ignore it. */
static int classify(const inst *in, int v)
{
	if (v == in->on_val)
		return 1;
	if (v == in->off_val)
		return 0;
	if (in->kind == EV_PC || in->on_val == in->off_val)
		return -1; /* programs are discrete: anything else is unrelated */
	int d_on = abs(v - in->on_val), d_off = abs(v - in->off_val);
	return d_on < d_off ? 1 : d_off < d_on ? 0 : -1;
}

/* MIDI-side state, falling back to what the key shows (or off). */
static int current_on(const inst *in)
{
	if (in->midi_on >= 0)
		return in->midi_on;
	return in->shown >= 0 ? in->shown ^ in->inverted : 0;
}

/* Mute: flip the state and send the On or Off value, or with single set
 * always the On value (the receiver does the toggling). */
static void mute_toggle(inst *in, int single)
{
	int next = !current_on(in);
	int val = next || single ? in->on_val : in->off_val;
	if (midi_send(g_midi, in->out.addr, in->kind, in->channel, in->number, val)) {
		send_alert(in);
		return;
	}
	in->midi_on = next;
	refresh_display(in);
}

static void key_down(inst *in)
{
	if (in->out.addr < 0) {
		LOG_INFO("%s: no output port available", in->context);
		send_alert(in);
		return;
	}
	switch (in->behaviour) {
	case BH_MCU_DEFAULT:
		/* the key lights only when the host says so */
		if (midi_send(g_midi, in->out.addr, EV_NOTE_ON, 0, in->number, 127))
			send_alert(in);
		break;
	case BH_MUTE_SINGLE:
		mute_toggle(in, 1);
		break;
	case BH_MUTE_TOGGLE:
	default:
		mute_toggle(in, 0);
		break;
	}
}

static void key_up(inst *in)
{
	if (in->behaviour == BH_MCU_DEFAULT && in->out.addr >= 0)
		midi_send(g_midi, in->out.addr, EV_NOTE_ON, 0, in->number, 0);
}

void plugin_on_midi(void *user, int src, int kind, int ch, int num, int val)
{
	(void)user;
	LOG_DEBUG("midi in %d:%d kind=%d ch=%d num=%d val=%d", ADDR_CLIENT(src), ADDR_PORT(src), kind, ch + 1, num, val);
	for (size_t i = 0; i < g_ninst; i++) {
		inst *in = g_inst[i];
		if (in->in.addr != src || in->kind != kind || in->channel != ch)
			continue;
		if ((kind == EV_CC || kind == EV_NOTE) && in->number != num)
			continue;
		int on;
		if (in->btype == BT_MCU)
			on = val > 0; /* 127 on, 1 blinking: both show as active */
		else if (in->behaviour == BH_MUTE_SINGLE)
			on = val == in->on_val ? !current_on(in) : -1; /* each On flips */
		else
			on = classify(in, val);
		if (on < 0)
			continue;
		in->midi_on = on;
		refresh_display(in);
	}
}

/* ------------------------------------------------------------------ */
/* property inspector                                                   */

/* Custom names that Linux-MIDI-snd_seq_dummy-Router gives to the
 * "Midi Through Port-N" ports, read on demand (only when a property
 * inspector asks for the port list). */
typedef struct {
	jdoc doc;
	char *text;
	const jval *ports;
} aliases;

static void aliases_load(aliases *al)
{
	memset(al, 0, sizeof *al);
	const char *xdg = getenv("XDG_CONFIG_HOME"), *home = getenv("HOME");
	char path[512];
	if (xdg && *xdg)
		snprintf(path, sizeof path, "%s/lmssdr/lmssdr.ports.json", xdg);
	else if (home)
		snprintf(path, sizeof path, "%s/.config/lmssdr/lmssdr.ports.json", home);
	else
		return;
	FILE *f = fopen(path, "rb");
	if (!f)
		return;
	if (fseek(f, 0, SEEK_END) == 0) {
		long n = ftell(f);
		if (n > 0 && n < (1 << 20) && (al->text = malloc((size_t)n + 1))) {
			rewind(f);
			if (fread(al->text, 1, (size_t)n, f) == (size_t)n)
				al->ports = jget(json_parse(&al->doc, al->text, (size_t)n), "ports");
		}
	}
	fclose(f);
}

static void aliases_free(aliases *al)
{
	jdoc_free(&al->doc);
	free(al->text);
}

static const char *alias_for(const aliases *al, const midi_port *p)
{
	int n;
	char key[8];
	if (!al->ports || strcmp(p->client, "Midi Through") || sscanf(p->name, "Midi Through Port-%d", &n) != 1)
		return NULL;
	snprintf(key, sizeof key, "%d", n);
	const char *name = jstr(jget(jget(al->ports, key), "name"), NULL);
	return name && *name ? name : NULL;
}

static void put_addr(int a)
{
	if (a < 0) {
		sb_puts(&g_out, "null");
		return;
	}
	char tmp[16];
	snprintf(tmp, sizeof tmp, "\"%d:%d\"", ADDR_CLIENT(a), ADDR_PORT(a));
	sb_puts(&g_out, tmp);
}

static void put_port_list(const midi_port *ports, size_t n, int dir, const aliases *al)
{
	sb_putc(&g_out, '[');
	int first = 1;
	for (size_t i = 0; i < n; i++) {
		const midi_port *p = &ports[i];
		if (!(p->dir & dir))
			continue;
		if (!first)
			sb_putc(&g_out, ',');
		first = 0;
		sb_puts(&g_out, "{\"addr\":");
		put_addr(p->addr);
		sb_puts(&g_out, ",\"client\":");
		sb_jstr(&g_out, p->client);
		sb_puts(&g_out, ",\"name\":");
		sb_jstr(&g_out, p->name);
		const char *alias = alias_for(al, p);
		if (alias) {
			sb_puts(&g_out, ",\"alias\":");
			sb_jstr(&g_out, alias);
		}
		sb_putc(&g_out, '}');
	}
	sb_putc(&g_out, ']');
}

/* full: the port lists too; otherwise only where this key's ports resolved
 * to (sent after every settings change, so it must stay small). */
static void send_ports(const char *context, int full)
{
	inst *in = find_inst(context);
	begin_event("sendToPropertyInspector", context);
	sb_puts(&g_out, ",\"payload\":{\"type\":");
	sb_puts(&g_out, full ? "\"ports\"" : "\"status\"");
	sb_puts(&g_out, ",\"midi\":");
	sb_puts(&g_out, g_midi ? "true" : "false");
	if (full) {
		size_t n;
		const midi_port *ports = midi_ports(g_midi, &n);
		aliases al;
		aliases_load(&al);
		sb_puts(&g_out, ",\"inputs\":");
		put_port_list(ports, n, PORT_IN, &al);
		sb_puts(&g_out, ",\"outputs\":");
		put_port_list(ports, n, PORT_OUT, &al);
		aliases_free(&al);
	}
	sb_puts(&g_out, ",\"inResolved\":");
	put_addr(in ? in->in.addr : -1);
	sb_puts(&g_out, ",\"outResolved\":");
	put_addr(in ? in->out.addr : -1);
	sb_puts(&g_out, "}}");
	send_out();
}

/* ------------------------------------------------------------------ */
/* events from OpenDeck                                                 */

static void apply_settings(inst *in, const jval *settings)
{
	parse_settings(in, settings);
	resolve(in);
	sync_inputs(0);
}

void plugin_on_message(const jval *msg)
{
	const char *event = jstr(jget(msg, "event"), "");
	const char *context = jstr(jget(msg, "context"), NULL);
	const char *action = jstr(jget(msg, "action"), NULL);
	const jval *payload = jget(msg, "payload");
	LOG_DEBUG("event %s %s", event, context ? context : "");

	if (!context || (action && strcmp(action, ACTION_UUID)))
		return; /* device/application events, or another plugin's action */

	inst *in = find_inst(context);

	if (!strcmp(event, "keyDown")) {
		if (!in) { /* e.g. inside a multi action: never appeared */
			if (!(in = new_inst(context)))
				return;
			apply_settings(in, jget(payload, "settings"));
		}
		key_down(in);
	} else if (!strcmp(event, "keyUp")) {
		if (in)
			key_up(in);
	} else if (!strcmp(event, "willAppear")) {
		if (!in && !(in = new_inst(context)))
			return;
		apply_settings(in, jget(payload, "settings"));
		in->visible = 1;
		in->shown = jint(jget(payload, "state"), 0);
		if (in->midi_on < 0) /* nothing heard yet: trust the saved state */
			in->midi_on = (in->shown ? 1 : 0) ^ in->inverted;
		refresh_display(in);
	} else if (!strcmp(event, "willDisappear")) {
		if (in)
			in->visible = 0;
	} else if (!strcmp(event, "didReceiveSettings")) {
		if (!in && !(in = new_inst(context)))
			return;
		int icon = in->icon;
		apply_settings(in, jget(payload, "settings"));
		if (icon >= 0 && in->icon != icon)
			send_images(in);
		refresh_display(in);
		if (g_pi_context && !strcmp(g_pi_context, context))
			send_ports(context, 0); /* resolution status may have changed */
	} else if (!strcmp(event, "propertyInspectorDidAppear")) {
		free(g_pi_context);
		g_pi_context = strdup(context);
	} else if (!strcmp(event, "propertyInspectorDidDisappear")) {
		if (g_pi_context && !strcmp(g_pi_context, context)) {
			free(g_pi_context);
			g_pi_context = NULL;
		}
	} else if (!strcmp(event, "sendToPlugin")) {
		const char *req = jstr(jget(payload, "request"), "");
		if (!strcmp(req, "ports"))
			send_ports(context, 1);
	}
}

void plugin_on_topology(void)
{
	for (size_t i = 0; i < g_ninst; i++)
		resolve(g_inst[i]);
	sync_inputs(1); /* ports that came back lost their subscriptions */
	if (g_pi_context)
		send_ports(g_pi_context, 1);
}

void plugin_init(ws_t *ws, midi_t *midi)
{
	g_ws = ws;
	g_midi = midi;
}
