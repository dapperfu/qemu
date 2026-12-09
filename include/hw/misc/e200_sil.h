/*
 * e200 software-in-the-loop harness interface
 *
 * e200 fork only (github.com/dapperfu/qemu, branch e200-vle-mpc5744p).
 * Written with AI assistance; under docs/devel/code-provenance.rst it must
 * never be submitted to upstream QEMU.
 *
 * Copyright (c) 2026 the e200 fork authors.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#ifndef HW_MISC_E200_SIL_H
#define HW_MISC_E200_SIL_H

#include "chardev/char-fe.h"
#include "hw/core/sysbus.h"
#include "hw/misc/e200_board.h"
#include "qemu/queue.h"
#include "qemu/timer.h"
#include "qobject/qdict.h"
#include "qom/object.h"

#define TYPE_E200_SIL "e200-sil-bridge"
OBJECT_DECLARE_SIMPLE_TYPE(E200SILState, E200_SIL)

/* The version of the protocol, the "v" of every message */
#define E200_SIL_VERSION        2
/* The longest frame, its end of line included */
#define E200_SIL_MAX_LINE       65536
/* The most requests that can wait for their time */
#define E200_SIL_MAX_DEFERRED   4096
/*
 * What an EDGE_BATCH envelope adds to its edges; a batch is split so that
 * no frame from QEMU is longer than E200_SIL_MAX_LINE either
 */
#define E200_SIL_BATCH_OVERHEAD 256

/*
 * How messages are put into bytes and taken out of them. The protocol
 * works on QDicts; a codec only frames and encodes them, so that another
 * encoding can come without a change to what a message means.
 */
typedef struct E200SILCodec {
    const char *name;
    /*
     * Take received bytes. Calls @frame for each whole message, with the
     * decoded QDict or NULL and the reason it is not one.
     */
    void (*receive)(E200SILState *s, const uint8_t *buf, int size,
                    void (*frame)(E200SILState *s, QDict *msg,
                                  const char *error));
    void (*encode)(QDict *msg, GString *out);
} E200SILCodec;

extern const E200SILCodec e200_sil_json_lines;

typedef struct E200SILDeferred E200SILDeferred;

typedef enum {
    E200_SIL_FREE,          /* the machine runs on its own */
    E200_SIL_LOCKSTEP,      /* the machine runs between sync boundaries */
} E200SILMode;

typedef enum {
    E200_SIL_DISCONNECT_RELEASE,    /* default: unplug the plant */
    E200_SIL_DISCONNECT_HOLD,       /* leave drives and faults as they are */
} E200SILDisconnect;

typedef enum {
    E200_SIL_WAVE_NONE,
    E200_SIL_WAVE_SQUARE,
    E200_SIL_WAVE_SINE,
    E200_SIL_WAVE_TRIANGLE,
    E200_SIL_WAVE_SAWTOOTH,
    E200_SIL_WAVE_RAMP,
} E200SILWaveShape;

/*
 * One compact waveform the virtual timer plays. A long free-running
 * square or sine does not fill the deferred DRIVE queue.
 */
typedef struct E200SILWave {
    bool active;
    int net;
    int64_t seq;            /* of the WAVE, which CANCEL names */
    E200SILWaveShape shape;
    int64_t start_ns;
    int64_t period_ns;
    int64_t high_ns;        /* square */
    int64_t step_ns;
    int64_t offset_uv;
    int64_t amplitude_uv;
    int64_t from_uv;        /* ramp */
    int64_t to_uv;
    int64_t duration_ns;    /* ramp */
    uint64_t count;         /* periods, or steps for ramp */
    uint64_t index;         /* periods or steps done */
    bool release;           /* release the net when the wave ends */
    bool level;             /* last square level */
    bool started;           /* first sample at start_ns has been applied */
} E200SILWave;

struct E200SILState {
    SysBusDevice parent_obj;

    CharFrontend chr;
    E200BoardState *board;
    char *soc;
    char *machine;
    char *map_hash;
    bool strict;
    uint32_t sync_timeout_ms;

    const E200SILCodec *codec;
    GString *line;
    bool overflow;

    bool connected;
    bool ready;
    char *session;
    int64_t last_seq;
    uint64_t out_seq;
    uint32_t rejected;

    E200SILMode mode;
    E200SILDisconnect on_disconnect;
    bool batch;
    int64_t quantum_ns;
    GArray *batched;        /* QDict * of the edges since the last SYNC */
    size_t batched_bytes;   /* their encoded length */
    uint32_t events;        /* OBSERVE events since the last SYNC */

    /*
     * Requests with a time still to come, by time and then by seq, and
     * the compact WAVE schedules, one per net that has a wave. One timer
     * plays both, so that what is due at the same time takes effect in
     * the order of the seq of its request, whatever its kind.
     */
    QTAILQ_HEAD(, E200SILDeferred) deferred;
    unsigned num_deferred;
    E200SILWave *waves;     /* by net */
    QEMUTimer plant_timer;

    /* Lockstep */
    bool running;           /* between CONTINUE and the next boundary */
    int64_t boundary;       /* the boundary the machine runs to or is at */
    uint64_t boundary_count;
    int64_t sync_seq;       /* seq of the last SYNC, which CONTINUE names */
    QEMUTimer run_timer;
    QEMUTimer sync_timeout;
    VMChangeStateEntry *vmstate;

    bool *leds;             /* by LED: lit, as last reported */
    uint32_t num_leds;
    bool reset_pending;     /* a RESET of the harness is under way */
    int64_t reset_seq;
    uint32_t reset_generation;  /* resets of the machine so far */

    /* Set while a harness is connected: its session cannot be migrated */
    Error *migration_blocker;
};

typedef struct MPC57xxSIUL2State MPC57xxSIUL2State;

/* Report the firmware's reads of pads with no defined level as DIAG */
void e200_sil_attach_siul2(E200SILState *s, MPC57xxSIUL2State *siul2);

#endif
