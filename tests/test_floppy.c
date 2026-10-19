/*
 * test_floppy.c
 *
 * The floppy interface: what the multi firmware detects at boot, and how
 * the head steps for a Shugart host's STEP and DIR, or for an Apple2 host's
 * stepper phases.
 *
 * Written & released by Mike Shevchenko <mike.shevchenko@gmail.com>
 *
 * This is free and unencumbered software released into the public domain.
 * See the file COPYING for more details, or visit <http://unlicense.org>.
 */

#include "harness.h"

#define PA 0
#define PB 1
#define STEP_IRQ 28 /* TIM2, capturing STEP */

/* The head's track: the apple2 target gives the cylinder in half tracks. */
static unsigned int track(void)
{
    struct track_info ti;
    floppy_get_track(&ti);
    return (TARGET == TARGET_apple2) ? ti.cyl / 2 : ti.cyl;
}

#if TARGET_SUPPORTS_APPLE2

/* The stepper phases on, bits 0 to 3, on their pins: phase 0 on PA10, 1 on
 * PA9, 2 on PB0 and 3 on PA1; active high. */
static void set_phases(unsigned int pha)
{
    pin_set(PA, 10, pha & 1);
    pin_set(PA, 9, pha & 2);
    pin_set(PB, 0, pha & 4);
    pin_set(PA, 1, pha & 8);
}

/* An Apple2 host steps the head a half track at a time by turning on the
 * phase next to the current one, as DOS 3.3 does, through the pairs of
 * phases between them: the eight states of a seek, at most two phases on. */
static const uint8_t seek_states[8] = { 1, 3, 2, 6, 4, 12, 8, 9 };

#endif

TEST(floppy_default_interface)
{
    drive_reset();
    board_reset();
    floppy_set_fintf_mode();
#if TARGET == TARGET_multi
    CHECK(ff_cfg.interface == FINTF_AUTO);
    CHECK(log_has("Intf IBM PC"));

    /* On 415/105 auto ignores JC; explicit JC follows it in both positions. */
    ft_fw_log_clear();
    pin_set(PA, 9, FALSE);
    floppy_set_fintf_mode();
    CHECK(log_has("Intf IBM PC"));
    ft_fw_log_clear();
    ff_cfg.interface = FINTF_JC;
    floppy_set_fintf_mode();
    CHECK(log_has("Intf IBM PC"));
    ft_fw_log_clear();
    pin_set(PA, 9, TRUE);
    floppy_set_fintf_mode();
    CHECK(log_has("Intf Shugart"));
#else
    CHECK(ff_cfg.interface == FINTF_JC);
    CHECK(log_has("Intf Shugart"));
#endif
}

#if TARGET == TARGET_multi /* detection at boot */

TEST(floppy_interface_selection)
{
    unsigned int i;

    /* Every fixed Shugart-family interface suppresses Apple2 detection. */
    for (i = 0; i <= FINTF_JPPC; i++) {
        drive_reset();
        board_reset();
        set_phases(0, FALSE);
        ff_cfg.interface = i;
        floppy_detect_interface(20);
        CHECK(!apple2_mode);
        CHECK(time_now() == time_ms(20));
    }

    /* Forced Apple2 needs no phase samples, but keeps the settling delay. */
    drive_reset();
    board_reset();
    ff_cfg.interface = FINTF_APPLE2;
    floppy_detect_interface(20);
    CHECK(apple2_mode);
    CHECK(time_now() == time_ms(20));

    /* Unknown values, as well as auto and jc, permit detection. */
    for (i = 0; i < 3; i++) {
        drive_reset();
        board_reset();
        set_phases(0, FALSE);
        ff_cfg.interface = (i == 0) ? FINTF_AUTO
            : (i == 1) ? FINTF_JC : FINTF_JPPC + 1;
        floppy_detect_interface(20);
        CHECK(apple2_mode);
        CHECK(time_now() == time_ms(20));
    }
}

TEST(floppy_detect_apple2_at_rest)
{
    drive_reset();
    board_reset();
    set_phases(0);
    apple2_detect(200);
    CHECK(apple2_mode);
    CHECK(log_has("Apple2 on (200/200/200/200 200ms)"));
}

/* After a warm reset the Agat's controller may hold phase 0 on. */
TEST(floppy_detect_apple2_one_phase_on)
{
    drive_reset();
    board_reset();
    set_phases(1);
    apple2_detect(200);
    CHECK(apple2_mode);
    CHECK(log_has("Apple2 on (0/200/200/200 200ms)"));
}

/* A host stopped on a half track holds two phases on: 0 and 1 leave only
 * phases 2 and 3 low, STEP among them, which a Shugart host never holds. */
TEST(floppy_detect_apple2_phases_0_1_on)
{
    drive_reset();
    board_reset();
    set_phases(3);
    apple2_detect(200);
    CHECK(apple2_mode);
    CHECK(log_has("Apple2 on (0/0/200/200 200ms)"));
}

TEST(floppy_detect_apple2_phases_1_2_on)
{
    drive_reset();
    board_reset();
    set_phases(6);
    apple2_detect(200);
    CHECK(apple2_mode);
    CHECK(log_has("Apple2 on (200/0/0/200 200ms)"));
}

/* A Shugart host leaves the phase pins high but for DIR, PB0. */
TEST(floppy_detect_shugart)
{
    drive_reset();
    board_reset();
    pin_set(PB, 0, FALSE);
    apple2_detect(200);
    CHECK(!apple2_mode);
    CHECK(log_has("Apple2 off"));
}

/* On QFN32 the JC strap holds PA9 low: with DIR, two phase inputs low,
 * neither of them STEP, which is still a Shugart host. */
TEST(floppy_detect_shugart_jc_strapped)
{
    drive_reset();
    board_reset();
    pin_set(PA, 9, FALSE);
    pin_set(PB, 0, FALSE);
    apple2_detect(200);
    CHECK(!apple2_mode);
    CHECK(log_has("Apple2 off"));
}

/* A host seeking during the window, a millisecond in each state. */
static void seeking(time_t now)
{
    set_phases(seek_states[(now / time_ms(1)) % 8]);
}

TEST(floppy_detect_apple2_seeking)
{
    drive_reset();
    board_reset();
    clock_hook = seeking;
    seeking(0);
    apple2_detect(200);
    CHECK(apple2_mode);
}

#endif

#if TARGET_SUPPORTS_APPLE2

static unsigned int seek_state; /* in seek_states[], even: one phase on */

static void seek(int halftracks)
{
    unsigned int i, n = (halftracks > 0) ? halftracks : -halftracks;

    for (i = 0; i < 2*n; i++) {
        seek_state = (seek_state + ((halftracks > 0) ? 1 : 7)) % 8;
        set_phases(seek_states[seek_state]);
        clock_run_ms(5);
    }
}

static void apple2_boot(void)
{
    drive_reset();
    board_reset();
    set_phases(0);
#if TARGET == TARGET_multi
    apple2_detect(200);
#endif
    REQUIRE(apple2_mode);
    floppy_init();
    floppy_set_cyl(0, 0);
    pin_set(PA, 0, FALSE); /* selected */
    /* Phase 0 on, the head at track 0, so that the steps start from it. */
    seek_state = 0;
    set_phases(seek_states[0]);
    clock_run_ms(5);
}

TEST(floppy_apple2_steps)
{
    apple2_boot();
    seek(6);
    CHECK_EQ(track(), 3);
    CHECK_EQ(nr_speaker_pulses, 6);
    seek(-4);
    CHECK_EQ(track(), 1);
    seek(-2);
    CHECK_EQ(track(), 0);
    /* No step out from track 0. */
    seek(-2);
    CHECK_EQ(track(), 0);
    CHECK_EQ(nr_speaker_pulses, 12);
}

#endif

#if (TARGET == TARGET_shugart) || (TARGET == TARGET_multi)

/* A Shugart host steps by a pulse on STEP, inward while DIR is low. */
static void shugart_boot(void)
{
    drive_reset();
    board_reset();
#if TARGET == TARGET_multi
    apple2_detect(200);
    REQUIRE(!apple2_mode);
#endif
    floppy_init();
    floppy_set_cyl(0, 0);
    pin_set(PA, 0, FALSE); /* selected */
}

static void steps(unsigned int nr, bool_t inward)
{
    pin_set(PB, 0, !inward);
    while (nr--) {
        irq_raise(STEP_IRQ);
        clock_run_ms(4);
    }
}

TEST(floppy_shugart_steps)
{
    shugart_boot();
    steps(5, TRUE);
    CHECK_EQ(track(), 5);
    steps(3, FALSE);
    CHECK_EQ(track(), 2);
    steps(4, FALSE);
    CHECK_EQ(track(), 0);
    CHECK_EQ(nr_speaker_pulses, 10);
    /* Deselected: no steps. */
    pin_set(PA, 0, TRUE);
    steps(2, TRUE);
    CHECK_EQ(track(), 0);
    /* No step beyond the last cylinder. */
    pin_set(PA, 0, FALSE);
    floppy_set_cyl(0, ff_cfg.max_cyl);
    steps(1, TRUE);
    CHECK_EQ(track(), ff_cfg.max_cyl);
}

#endif

/*
 * Local variables:
 * mode: C
 * c-file-style: "Linux"
 * c-basic-offset: 4
 * tab-width: 4
 * indent-tabs-mode: nil
 * End:
 */
