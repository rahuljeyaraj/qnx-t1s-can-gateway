/*
 * SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * The chassis node: a Seeed Studio XIAO RP2350 with an MCP2518FD CAN FD
 * controller board (Soldered 333020) on the demo's CAN FD bus. It sends
 * the steering potentiometer as HAND_WHEEL and the speed knob as
 * CHASSIS_SPEED, and moves the front-axle servo from WHEEL_CMD. The logic
 * is in chassis.c; this file moves data between it and the hardware.
 * README.md has the wiring and the serial commands.
 *
 * The CAN driver is Pierre Molinaro's ACAN2517FD (MIT licence). The
 * controller's INT pin is on D7: its low level runs the library's
 * interrupt handler, which moves frames between the controller and two
 * buffers that the loop reads and fills.
 *
 * The node starts and keeps working with no CAN board attached: it logs
 * that the board does not answer, tries again every second, and goes on
 * reading its inputs, so the wiring can be checked from the serial port.
 */

#include <ACAN2517FD.h>
#include <Arduino.h>
#include <SPI.h>
#include <Servo.h>
#include <hardware/watchdog.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "chassis.h"

/*
 * Pins, as XIAO pads. The RP2350 has no strapping pins on its pads, and
 * Serial is the USB port, so D6 and D7 (UART0) are free for other use.
 * The potentiometer needs an ADC pad, and only D0 to D2 have one.
 */
static const uint8_t PIN_SERVO = D0; /* front axle, SG90 class */
static const uint8_t PIN_POT = D1;   /* wiper; ADC1 */
static const uint8_t PIN_CAN_CS = D3;
static const uint8_t PIN_ENC_A = D4;   /* to GND, internal pull-up */
static const uint8_t PIN_ENC_B = D5;   /* to GND, internal pull-up */
static const uint8_t PIN_PUSH = D6;    /* to GND, internal pull-up */
static const uint8_t PIN_CAN_INT = D7; /* active low, push-pull */
static const uint8_t PIN_CAN_SCK = D8;
static const uint8_t PIN_CAN_SDO = D9;	/* the controller's output */
static const uint8_t PIN_CAN_SDI = D10; /* the controller's input */
/* The XIAO's own LED, lit when the pin is low. */
static const uint8_t PIN_STATUS_LED = LED_BUILTIN;

/* The knob's detents give a full quadrature cycle, four edges, each. */
static const uint8_t ENC_EDGES_PER_DETENT = 4;

/* Nominal bit rate; the data phase runs at four times this. */
static const uint32_t CAN_BITRATE = 500UL * 1000;

/* Servo pulse limits the library enforces; the node stays well inside. */
static const uint16_t SERVO_MIN_US = 500;
static const uint16_t SERVO_MAX_US = 2500;

/* The watchdog resets the node if the loop stops for this long. */
static const uint32_t WATCHDOG_MS = 2000;

/* Loop timers. */
static const uint32_t CAN_RETRY_MS = 1000;   /* controller start-up retries */
static const uint32_t HEALTH_MS = 1000;	     /* controller state checks */
static const uint32_t LOG_MS = 1000;	     /* status line */
static const uint32_t SELFTEST_LOG_MS = 250; /* self-test line */

/* CiTREC bits (MCP25xxFD family reference manual, DS20005678). */
static const uint32_t TREC_TXWARN = 1UL << 18;
static const uint32_t TREC_RXBP = 1UL << 19;
static const uint32_t TREC_TXBP = 1UL << 20;
static const uint32_t TREC_TXBO = 1UL << 21;
static const uint32_t TREC_FLAGS = 0x3fUL << 16;

/*
 * The start-up errors of a controller that is not there, or does not
 * answer on SPI: it never reaches configuration mode, or reads back
 * nothing it wrote.
 */
static const uint32_t CAN_NO_ANSWER =
    ACAN2517FD::kRequestedConfigurationModeTimeOut |
    ACAN2517FD::kReadBackErrorWith1MHzSPIClock |
    ACAN2517FD::kReadBackErrorWithFullSpeedSPIClock;

static ACAN2517FD can(PIN_CAN_CS, SPI, PIN_CAN_INT);
static Servo servo;

static struct chassis_conf conf;
static struct chassis node;
static struct chassis_quad quad;

static bool can_ok;	    /* the controller runs in CAN FD mode */
static bool can_recovering; /* a recovery from restricted mode was tried */
static uint32_t can_err;    /* last start-up error, for the log */
static uint32_t can_flags;  /* CiTREC flags at the last check */
static uint32_t can_retry_ms;
static uint32_t next_pot_ms;
static uint32_t next_health_ms;
static uint32_t next_log_ms;
static uint16_t servo_us; /* the pulse width on the servo */
static uint32_t tx_sent;
static uint32_t tx_dropped;  /* frames the controller could not take */
static uint32_t log_dropped; /* log lines the USB port had no room for */
static uint32_t loops;	     /* loop passes since start-up */
static uint32_t loops_seen;  /* loops at the last status line */

/*
 * Writes one log line to the USB serial port, or drops it. The core's
 * write waits for a host that is connected but does not read, up to a
 * second at a time, and that must never hold up the frames. So a line
 * goes out only if the port has room for all of it now.
 */
static void
say(const char *fmt, ...)
{
	char buf[200];
	va_list ap;
	int n;

	va_start(ap, fmt);
	n = vsnprintf(buf, sizeof(buf), fmt, ap);
	va_end(ap);
	if (n <= 0)
		return;
	if ((size_t)n >= sizeof(buf))
		n = sizeof(buf) - 1;
	if (Serial.availableForWrite() < n) {
		log_dropped++;
		return;
	}
	Serial.write((const uint8_t *)buf, (size_t)n);
}

/* The pin interrupt of both encoder contacts. */
static void
enc_isr(void)
{
	chassis_quad_edge(&quad, digitalRead(PIN_ENC_A) != LOW,
	    digitalRead(PIN_ENC_B) != LOW);
}

/*
 * Starts the CAN controller: CAN FD with bit rate switching, ISO CRC.
 * Returns 0 or ACAN2517FD's error bits; on an error the controller is
 * reset and can be started again.
 */
static uint32_t
can_start(void)
{
	/*
	 * 40 MHz crystal without the PLL. 500 kbit/s nominal (80 time
	 * quanta) and 2 Mbit/s data (20), each sampled at 80 %, with
	 * automatic transmitter delay compensation: the worked example in
	 * the MCP25xxFD family reference manual (DS20005678, bit time
	 * configuration example). ACAN2517FD computes the same values;
	 * setting them here keeps them fixed if the library changes. The
	 * other nodes must use the same bit rates, and config/can-setup.sh
	 * sets the same segments on the Pi.
	 */
	ACAN2517FDSettings s(ACAN2517FDSettings::OSC_40MHz, CAN_BITRATE,
	    DataBitRateFactor::x4);
	uint32_t err;

	s.mBitRatePrescaler = 1;
	s.mArbitrationPhaseSegment1 = 63;
	s.mArbitrationPhaseSegment2 = 16;
	s.mArbitrationSJW = 16;
	s.mDataPhaseSegment1 = 15;
	s.mDataPhaseSegment2 = 4;
	s.mDataSJW = 4;
	s.mTDCO = 15;
	s.mRequestedMode = ACAN2517FDSettings::NormalFD;
	s.mISOCRCEnabled = true;
	/*
	 * Every frame the node sends is a state that the next one
	 * replaces. A frame nobody acknowledges (a pulled cable, a Pi
	 * without its CAN stack) is given up after three attempts instead
	 * of blocking newer ones, and only a few wait in the driver, so the
	 * bus never gets a burst of old values when it comes back.
	 */
	s.mControllerTransmitFIFORetransmissionAttempts =
	    ACAN2517FDSettings::ThreeAttempts;
	s.mDriverTransmitFIFOSize = 4;

	err = can.begin(s, [] { can.isr(); });
	if (err != 0) {
		can.end();
		return (err);
	}
	say("can: %lu bit/s nominal, %lu bit/s data, sample points"
	    " %lu %% and %lu %%\n",
	    (unsigned long)s.actualArbitrationBitRate(),
	    (unsigned long)s.actualDataBitRate(),
	    (unsigned long)s.arbitrationSamplePointFromBitStart(),
	    (unsigned long)s.dataSamplePointFromBitStart());
	return (0);
}

/* Tries to start the controller; on failure, again after CAN_RETRY_MS. */
static void
can_try(uint32_t now)
{
	uint32_t err;

	err = can_start();
	if (err == 0) {
		can_ok = true;
		can_recovering = false;
		can_flags = 0;
		can_err = 0;
		next_health_ms = now + HEALTH_MS;
		say("can: running\n");
		return;
	}
	if (err != can_err) {
		if ((err & CAN_NO_ANSWER) != 0)
			say("can: board absent, the controller does not"
			    " answer on SPI (error bits 0x%lx); retrying\n",
			    (unsigned long)err);
		else
			say("can: controller start failed, error bits 0x%lx;"
			    " retrying\n",
			    (unsigned long)err);
	}
	can_err = err;
	can_retry_ms = now + CAN_RETRY_MS;
}

/* Stops the controller and lets the loop start it again. */
static void
can_restart(uint32_t now, const char *why)
{
	say("can: %s: restarting the controller\n", why);
	can.end();
	can_ok = false;
	can_err = 0;
	can_retry_ms = now;
}

/*
 * Checks the controller once per HEALTH_MS: it must be in CAN FD mode,
 * and the error state is logged when it changes. A controller that has
 * dropped out of CAN FD mode, or stays bus-off, is restarted.
 */
static void
can_health(uint32_t now)
{
	ACAN2517FDSettings::OperationMode mode;
	uint32_t trec, flags;

	if (!can_ok || !chassis_due(now, next_health_ms))
		return;
	next_health_ms = now + HEALTH_MS;

	mode = can.currentOperationMode();
	if (mode != ACAN2517FDSettings::NormalFD) {
		if (mode == ACAN2517FDSettings::RestrictedOperation &&
		    !can_recovering) {
			say("can: restricted mode: recovering\n");
			can_recovering = true;
			(void)can.recoverFromRestrictedOperationMode();
			return;
		}
		can_restart(now, "controller not in CAN FD mode");
		return;
	}
	can_recovering = false;

	trec = can.errorCounters();
	flags = trec & TREC_FLAGS;
	if (flags == can_flags && (flags & TREC_TXBO) != 0) {
		/* Still bus-off one check later: start afresh. */
		can_restart(now, "still bus-off");
		return;
	}
	if (flags != can_flags)
		say("can: tec %lu rec %lu%s%s%s%s\n",
		    (unsigned long)((trec >> 8) & 0xff),
		    (unsigned long)(trec & 0xff),
		    (flags & TREC_TXWARN) != 0 ? " tx-warning" : "",
		    (flags & TREC_TXBP) != 0 ? " tx-passive" : "",
		    (flags & TREC_RXBP) != 0 ? " rx-passive" : "",
		    (flags & TREC_TXBO) != 0 ? " bus-off" : "");
	can_flags = flags;
}

static void
frame_from_can(struct chassis_frame *f, const CANFDMessage &m)
{
	memset(f, 0, sizeof(*f));
	f->id = m.id;
	f->ext = m.ext;
	f->fd = m.type == CANFDMessage::CANFD_NO_BIT_RATE_SWITCH ||
	    m.type == CANFDMessage::CANFD_WITH_BIT_RATE_SWITCH;
	f->brs = m.type == CANFDMessage::CANFD_WITH_BIT_RATE_SWITCH;
	f->len = m.len > CHASSIS_FRAME_MAX ? CHASSIS_FRAME_MAX : m.len;
	memcpy(f->data, m.data, f->len);
}

/* Hands a frame to the controller, or counts it as dropped. */
static void
can_send(const struct chassis_frame *f)
{
	CANFDMessage m;

	if (!can_ok) {
		tx_dropped++;
		return;
	}
	m.id = f->id;
	m.ext = f->ext;
	if (!f->fd)
		m.type = CANFDMessage::CAN_DATA;
	else if (f->brs)
		m.type = CANFDMessage::CANFD_WITH_BIT_RATE_SWITCH;
	else
		m.type = CANFDMessage::CANFD_NO_BIT_RATE_SWITCH;
	m.len = f->len;
	memcpy(m.data, f->data, f->len);
	if (can.tryToSend(m))
		tx_sent++;
	else
		tx_dropped++;
}

/* Sets the servo and the status LED. */
static void
outputs(uint32_t now)
{
	uint16_t us;

	us = chassis_servo_us(&node);
	if (us != servo_us) {
		servo_us = us;
		servo.writeMicroseconds(us);
	}
	digitalWrite(PIN_STATUS_LED,
	    chassis_status_led(&node, now, can_ok) ? LOW : HIGH);
}

/* Prints a signed value in 0.1 units, such as -12.3. */
static void
tenths(char *out, size_t size, int32_t v)
{
	uint32_t a;

	a = v < 0 ? (uint32_t)-v : (uint32_t)v;
	snprintf(out, size, "%s%lu.%lu", v < 0 ? "-" : "",
	    (unsigned long)(a / 10), (unsigned long)(a % 10));
}

static void
log_help(void)
{
	say("serial commands: t self-test (sweeps the servo, prints the"
	    " inputs), q leave it, s status, h help\n");
}

/* Logs what changed, and the status line. */
static void
log_state(uint32_t now)
{
	char knob[16], wheel[16], applied[16], speed[16];
	uint32_t ev;

	ev = chassis_events(&node);
	if ((ev & CHASSIS_EV_FRESH) != 0)
		say("wheel: WHEEL_CMD is arriving\n");
	if ((ev & CHASSIS_EV_STALE) != 0)
		say("wheel: no WHEEL_CMD, the servo holds at %d (0.1 deg)\n",
		    node.applied);
	if ((ev & CHASSIS_EV_ADC) != 0)
		say("pot: reading valid\n");
	if ((ev & CHASSIS_EV_NOADC) != 0)
		say("pot: reading not valid (%u), check the wiper wire\n",
		    node.pot_raw);
	if ((ev & CHASSIS_EV_PUSH) != 0)
		say("speed: knob pushed, speed 0\n");
	if ((ev & CHASSIS_EV_GATEWAY) != 0)
		say("gateway: GW_STATUS bits 0x%02x\n", node.gw_bits);

	if (!chassis_due(now, next_log_ms))
		return;
	if (node.selftest) {
		next_log_ms = now + SELFTEST_LOG_MS;
		loops_seen = loops;
		tenths(knob, sizeof(knob), node.knob_ddeg);
		tenths(applied, sizeof(applied), node.applied);
		tenths(speed, sizeof(speed), node.speed);
		say("selftest: pot raw %u angle %s %s | encoder A %d B %d"
		    " push %d count %d speed %s | servo %s deg %u us | can"
		    " %s\n",
		    node.pot_raw, knob, node.pot_valid ? "valid" : "INVALID",
		    digitalRead(PIN_ENC_A) == LOW ? 0 : 1,
		    digitalRead(PIN_ENC_B) == LOW ? 0 : 1,
		    digitalRead(PIN_PUSH) == LOW ? 1 : 0, node.enc_count, speed,
		    applied, chassis_servo_us(&node), can_ok ? "up" : "absent");
		return;
	}
	next_log_ms = now + LOG_MS;
	tenths(knob, sizeof(knob), node.knob_ddeg);
	tenths(wheel, sizeof(wheel), node.target);
	tenths(applied, sizeof(applied), node.applied);
	tenths(speed, sizeof(speed), node.speed);
	say("up %lu s, %lu loops/s, can %s, tx %lu dropped %lu, rx cmd %lu"
	    " repeat %lu short %lu other %lu, knob %s deg (raw %u%s), speed"
	    " %s (count %d), wheel %s applied %s%s, log dropped %lu\n",
	    (unsigned long)(now / 1000), (unsigned long)(loops - loops_seen),
	    can_ok ? "up" : "absent", (unsigned long)tx_sent,
	    (unsigned long)tx_dropped, (unsigned long)node.stats.rx_cmd,
	    (unsigned long)node.stats.rx_repeat,
	    (unsigned long)node.stats.rx_short,
	    (unsigned long)node.stats.rx_other, knob, node.pot_raw,
	    node.pot_valid ? "" : " INVALID", speed, node.enc_count, wheel,
	    applied, node.stale ? " (holding)" : "",
	    (unsigned long)log_dropped);
	loops_seen = loops;
}

/* Says what the node is, for a terminal that has just opened the port. */
static void
log_banner(void)
{
	say("chassis node\n");
	if (can_ok)
		say("can: running\n");
	else
		say("can: %s (error bits 0x%lx), trying again every second\n",
		    (can_err & CAN_NO_ANSWER) != 0 ?
			"board absent, the controller does not answer on SPI" :
			"not running",
		    (unsigned long)can_err);
	log_help();
}

/*
 * Reads one-letter commands from the serial port, and says hello when a
 * terminal opens it.
 */
static void
serial_commands(uint32_t now)
{
	static bool was_open;
	bool open;
	int ch;

	open = Serial.dtr();
	if (open && !was_open)
		log_banner();
	was_open = open;

	while ((ch = Serial.read()) >= 0) {
		switch (ch) {
		case 't':
			if (!node.selftest) {
				chassis_selftest(&node, now, true);
				next_log_ms = now;
				say("selftest: on. The servo sweeps; turn"
				    " the wheel and the knob, push the knob."
				    " q leaves it.\n");
			}
			break;
		case 'q':
			if (node.selftest) {
				chassis_selftest(&node, now, false);
				next_log_ms = now + LOG_MS;
				say("selftest: off, the servo holds\n");
			}
			break;
		case 's':
			next_log_ms = now;
			break;
		case 'h':
		case '?':
			log_banner();
			break;
		default:
			break;
		}
	}
}

void
setup(void)
{
	uint32_t now;
	bool wd;

	Serial.begin(115200);
	wd = watchdog_caused_reboot();

	/* Servo first, centred, so the axle is straight from the start. */
	chassis_conf_init(&conf);
	now = millis();
	chassis_init(&node, &conf, now);
	servo_us = chassis_servo_us(&node);
	servo.attach(PIN_SERVO, SERVO_MIN_US, SERVO_MAX_US);
	servo.writeMicroseconds(servo_us);

	pinMode(PIN_ENC_A, INPUT_PULLUP);
	pinMode(PIN_ENC_B, INPUT_PULLUP);
	pinMode(PIN_PUSH, INPUT_PULLUP);
	pinMode(PIN_STATUS_LED, OUTPUT);
	digitalWrite(PIN_STATUS_LED, HIGH);
	analogReadResolution(12);

	chassis_quad_init(&quad, ENC_EDGES_PER_DETENT,
	    digitalRead(PIN_ENC_A) != LOW, digitalRead(PIN_ENC_B) != LOW);
	attachInterrupt(digitalPinToInterrupt(PIN_ENC_A), enc_isr, CHANGE);
	attachInterrupt(digitalPinToInterrupt(PIN_ENC_B), enc_isr, CHANGE);
	chassis_pot(&node, (uint16_t)analogRead(PIN_POT));
	next_pot_ms = now + conf.pot_ms;
	next_log_ms = now + LOG_MS;

	/* No hardware chip select: the library drives the CS pin itself. */
	SPI.setSCK(PIN_CAN_SCK);
	SPI.setTX(PIN_CAN_SDI);
	SPI.setRX(PIN_CAN_SDO);
	SPI.begin(false);

	/* From here a stuck loop resets the node instead of hanging it. */
	rp2040.wdt_begin(WATCHDOG_MS);

	if (wd)
		say("chassis node: restarted by the watchdog\n");
	can_try(now);
}

void
loop(void)
{
	struct chassis_frame f;
	CANFDMessage m;
	uint32_t now;

	rp2040.wdt_reset();
	loops++;
	now = millis();
	serial_commands(now);
	if (!can_ok && chassis_due(now, can_retry_ms))
		can_try(now);

	while (can_ok && can.receive(m)) {
		if (m.type == CANFDMessage::CAN_REMOTE)
			continue;
		frame_from_can(&f, m);
		(void)chassis_rx(&node, now, &f);
	}

	if (chassis_due(now, next_pot_ms)) {
		next_pot_ms += conf.pot_ms;
		if (chassis_due(now, next_pot_ms))
			next_pot_ms = now + conf.pot_ms;
		chassis_pot(&node, (uint16_t)analogRead(PIN_POT));
	}
	chassis_encoder(&node, chassis_quad_count(&quad));
	chassis_push(&node, now, digitalRead(PIN_PUSH) == LOW);
	chassis_tick(&node, now);
	while (chassis_tx(&node, now, &f))
		can_send(&f);

	outputs(now);
	can_health(now);
	log_state(now);
	/* About one pass per millisecond; the idle time goes to the USB port.
	 */
	delay(1);
}
