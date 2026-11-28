/*
 * The SWIs SolveSpace's Wimp layer calls that riscos-mesa's fake RISC OS
 * (tests/host-harness/egl/fake_riscos.c) doesn't answer. Linked into the
 * Linux test build; see README.md. MIT licence.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <kernel.h>
#include "fake_riscos.h"

int extra_reports;                  /* Wimp_ReportError calls */
char extra_report_text[256];        /* the last one's text */
int extra_report_answer = 1;        /* what it returns in R1 */
int extra_iconbar_icons, extra_messages_sent, extra_extents_set;

static int extra(int no, _kernel_swi_regs *r, _kernel_oserror **e)
{
    *e = NULL;
    switch (no & ~0x20000) {
    case 0x06:                      /* OS_Byte: no keys held (129) */
        if (r->r[0] == 129) { r->r[1] = 0; r->r[2] = 0; }
        return 1;
    case 0x08:                      /* OS_File: no settings file; saves vanish */
        if (r->r[0] == 17) r->r[0] = 0;
        return 1;
    case 0x400C2:                   /* Wimp_CreateIcon */
        extra_iconbar_icons++;
        r->r[0] = 7;
        return 1;
    case 0x400CD:                   /* Wimp_SetIconState */
    case 0x400D0:                   /* Wimp_DragBox */
        return 1;
    case 0x400D7:                   /* Wimp_SetExtent */
        extra_extents_set++;
        return 1;
    case 0x400DE:                   /* Wimp_StartTask */
        r->r[0] = 0;
        return 1;
    case 0x400DF:                   /* Wimp_ReportError */
        extra_reports++;
        snprintf(extra_report_text, sizeof extra_report_text, "%s", (const char *) (long) r->r[0] + 4);
        fprintf(stderr, "host: Wimp_ReportError \"%s\"\n", extra_report_text);
        if (r->r[5] && !(r->r[1] & 3)) {
            /* Only the program's own buttons (3, 4, 5...): choose the second,
               or $REPORT. SolveSpace's "save changes?" box is Save, Don't
               Save, Cancel; the second lets the script's close request quit. */
            const char *names = (const char *) (long) r->r[5];
            fprintf(stderr, "host:   buttons \"%s\"\n", names);
            r->r[1] = getenv("REPORT") ? atoi(getenv("REPORT")) : strchr(names, ',') ? 4 : 3;
        } else {
            r->r[1] = extra_report_answer;
        }
        return 1;
    case 0x400E7:                   /* Wimp_SendMessage */
        extra_messages_sent++;
        return 1;
    case 0x4E381:                   /* URI_Dispatch */
        return 1;
    }
    return 0;
}

void extra_swis_install(void)
{
    fake_swi_hook = extra;
}
