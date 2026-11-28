/*
 * runfake.c - runs SolveSpace's RISC OS build on riscos-mesa's fake RISC OS
 * desktop (a Linux program: see README.md), from a script of events, and
 * saves pictures of the fake screen. After riscos-mesa's portrun.c.
 *
 * SCRIPT is a comma-separated list; each entry is followed by a null event:
 *   <n>             key press, RISC OS key code n (0x... for hex)
 *   c<x>:<y>[:<b>]  click at pixel x, y (buttons b: 4 Select (default),
 *                   2 Menu, 1 Adjust), held until "u". Positions are from
 *                   the top left of the newest window, the property
 *                   browser; the drawing is to its left, so x is negative
 *                   there. The click goes to the window under the pointer.
 *   m<x>:<y>        move the pointer there
 *   u               release the buttons
 *   s<i>[:<j>[:<k>]]  choose from the open menu (item numbers)
 *   w<d>            turn the scroll wheel by d
 *   r<w>x<h>        resize the window (OS units)
 *   n               one more null event
 *   d               save the screen as $OUT-<number>.ppm (numbers from 1)
 * FRAMES null events come first. The screen is also saved as $OUT-end.ppm
 * when the close request comes. MENUS=1 prints each menu opened.
 *
 * MIT licence.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <malloc.h>
#include <pthread.h>
#include <sys/mman.h>
#include <unistd.h>
#include "fake_riscos.h"

int app_main(int argc, char **argv);
void extra_swis_install(void);     /* extra_swis.c */

static int dumps;

static void save(const char *suffix)
{
    char name[512];
    FILE *f;
    int x, y;
    snprintf(name, sizeof name, "%s-%s.ppm", getenv("OUT") ? getenv("OUT") : "screen", suffix);
    f = fopen(name, "wb");
    if (!f) return;
    fprintf(f, "P6 %d %d 255\n", fake_screen.w, fake_screen.h);
    for (y = 0; y < fake_screen.h; y++)
        for (x = 0; x < fake_screen.w; x++) {
            unsigned p = fake_screen_pixel(x, y);
            fputc(p & 255, f); fputc((p >> 8) & 255, f); fputc((p >> 16) & 255, f);
        }
    fclose(f);
}

/* Called before each Wimp_Poll returns. Reason 13 isn't a Wimp event: the
   fake passes it through from the script, and the program ignores it. */
static void hook(int reason)
{
    if (reason == 13) {
        char number[16];
        snprintf(number, sizeof number, "%d", ++dumps);
        save(number);
    }
    if (reason == 3) save("end");
}

static int ac;
static char **av;

static void *run(void *unused)
{
    char *k = getenv("SCRIPT");
    fake_set_screen(getenv("WIDTH") ? atoi(getenv("WIDTH")) : 1920,
                    getenv("HEIGHT") ? atoi(getenv("HEIGHT")) : 1080, 0, 5);
    if (getenv("EIG0")) fake_screen.xeig = fake_screen.yeig = 0;
    fake_reset_clip();
    fake_wimp_nulls = getenv("FRAMES") ? atoi(getenv("FRAMES")) : 5;
    fake_wimp_hook = hook;
    extra_swis_install();
    fake_wimp_desktop = 1;
    fake_log_menus = getenv("MENUS") != NULL;
    while (k && *k) {
        int *e, i;
        e = fake_wimp_script[fake_wimp_script_len++];
        e[1] = e[2] = e[3] = -1;
        switch (*k) {
        case 'r': { int w = strtol(k + 1, &k, 0), h = strtol(k + 1, &k, 0); e[0] = 2; e[1] = w | (h << 16); break; }
        case 'c': e[0] = 6; e[3] = 0; goto numbers;
        case 'm': e[0] = FAKE_MOVE; goto numbers;
        case 's': e[0] = 9; goto numbers;
        case 'w': e[0] = FAKE_WHEEL; goto numbers;
        case 'u': e[0] = FAKE_RELEASE; k++; break;
        case 'n': e[0] = FAKE_NULL; k++; break;
        case 'd': e[0] = 13; k++; break;
        default:  e[0] = 8; e[1] = strtol(k, &k, 0); break;
        numbers:
            k++;
            for (i = 1; i <= 3; i++) { e[i] = strtol(k, &k, 0); if (*k != ':') break; k++; }
            if (e[0] == 6 && e[3] <= 0) e[3] = 4;
            break;
        }
        if (*k == ',') k++;
    }
    app_main(ac, av);
    fprintf(stderr, "host: app_main returned after %d polls\n", fake_wimp_polls);
    return NULL;
}

int main(int argc, char **argv)
{
    pthread_attr_t a;
    pthread_t t;
    void *stack;
    ac = argc; av = argv;
    /* SWI blocks hold addresses in 32 bits: keep the heap and stack low. */
    mallopt(M_ARENA_MAX, 1); mallopt(M_MMAP_MAX, 0); mallopt(M_TOP_PAD, 64 << 20);
    stack = mmap((void *) 0x60000000, 8 << 20, 3, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
    pthread_attr_init(&a);
    pthread_attr_setstack(&a, stack, 8 << 20);
    pthread_create(&t, &a, run, 0);
    pthread_join(t, 0);
    fflush(stdout);
    _exit(0);
}
