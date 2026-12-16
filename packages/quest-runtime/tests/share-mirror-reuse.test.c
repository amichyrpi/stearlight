#define _GNU_SOURCE
#include <assert.h>
#include <dlfcn.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <X11/Xlib.h>
#include "../linux/share-mirror.h"

static struct QuestShareMirror mirror;
static unsigned replies;

static struct QuestShareMirror* map_fixture(int create) {
    assert(create);
    return &mirror;
}

static void read_fixture(Display* display, char* pixels, long length) {
    assert(display == (Display*)&mirror);
    memset(pixels, 0, (size_t)length);
    ++replies;
}

static void* resolve_fixture(void* handle, const char* name) {
    assert(handle == RTLD_NEXT && !strcmp(name, "_XReadPad"));
    return (void*)read_fixture;
}

#define quest_share_map map_fixture
#define dlsym resolve_fixture
#include "../linux/steam-capture.h"
#undef dlsym
#undef quest_share_map

int main(void) {
    char* pixels = calloc(1, sizeof(mirror.pixels));
    struct QuestRootCapture* capture = quest_capture_state();
    assert(pixels && capture);
    capture->display = (Display*)&mirror;
    capture->pixels = pixels;

    mirror.frame = 1;
    mirror.sequence = 2;
    memset(mirror.pixels, 0x28, sizeof(mirror.pixels));
    _XReadPad(capture->display, pixels, sizeof(mirror.pixels));
    assert(!memcmp(pixels, mirror.pixels, sizeof(mirror.pixels)));

    mirror.frame = 2;
    mirror.sequence = 4;
    memset(mirror.pixels, 0xa8, sizeof(mirror.pixels));
    _XReadPad(capture->display, pixels, sizeof(mirror.pixels));
    assert(!memcmp(pixels, mirror.pixels, sizeof(mirror.pixels)));

    mirror.frame = 3;
    mirror.sequence = 5; // The producer has started writing an incomplete frame.
    memset(mirror.pixels, 0x4c, sizeof(mirror.pixels));
    _XReadPad(capture->display, pixels, sizeof(mirror.pixels));
    XImage image = {.data = pixels, .bytes_per_line = QUEST_SHARE_WIDTH * 4};
    assert(!quest_refresh_capture(capture, &image));
    for (size_t i = 0; i < sizeof(mirror.pixels); ++i) assert((unsigned char)pixels[i] == 0xa8);
    assert(replies == 3);

    free(pixels);
    free(capture);
    puts("Capture delivered both frames into the same buffer and preserved it on an incomplete frame.");
}
