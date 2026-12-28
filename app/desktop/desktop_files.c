#include "desktop_files.h"

#include <stdlib.h>
#include <string.h>
#include <strings.h>

int dt_file_compare(const dt_file_t* a, const dt_file_t* b) {
    if(a->is_dir != b->is_dir) return a->is_dir ? -1 : 1;
    const int order = strcasecmp(a->name, b->name);
    return order ? order : strcmp(a->name, b->name);
}

void dt_files_clear(dt_files_t* files) {
    for(int i = 0; i < files->count; i++) free(files->item[i].name);
    memset(files, 0, sizeof(*files));
}

void dt_files_scan_cancel(dt_files_scan_t* scan) {
    dt_files_clear(&scan->win);
    free(scan->anchor.name);
    memset(scan, 0, sizeof(*scan));
}

void dt_files_scan_begin(dt_files_scan_t* scan, bool up, const dt_file_t* anchor) {
    char* name = anchor ? strdup(anchor->name) : NULL; /* it may be part of the scan */
    const bool is_dir = anchor && anchor->is_dir;
    dt_files_scan_cancel(scan);
    scan->up = up;
    scan->anchor.name = name;
    scan->anchor.is_dir = is_dir;
}

void dt_files_scan_add(dt_files_scan_t* scan, const char* name, bool is_dir, uint32_t size) {
    dt_files_t* win = &scan->win;
    dt_file_t file = {.name = (char*)name, .size = size, .is_dir = is_dir};
    win->total++;

    if(scan->anchor.name) {
        const int order = dt_file_compare(&file, &scan->anchor);
        if(scan->up ? order > 0 : order < 0) {
            scan->outside++;
            return;
        }
    }

    int at = win->count;
    while(at > 0 && dt_file_compare(&win->item[at - 1], &file) > 0) at--;

    /* A full window loses the entry that is farthest from the anchor. */
    const bool full = win->count == DT_FILES_WINDOW;
    if(full && at == (scan->up ? 0 : DT_FILES_WINDOW)) return;

    file.name = strdup(name);
    if(!file.name) {
        scan->out_of_memory = true;
        return;
    }
    if(full && scan->up) {
        free(win->item[0].name);
        at--;
        memmove(&win->item[0], &win->item[1], (size_t)at * sizeof(file));
    } else {
        if(full) free(win->item[--win->count].name);
        memmove(&win->item[at + 1], &win->item[at], (size_t)(win->count - at) * sizeof(file));
        win->count++;
    }
    win->item[at] = file;
}

void dt_files_scan_end(dt_files_scan_t* scan, dt_files_t* files) {
    dt_files_clear(files);
    *files = scan->win;
    files->before = scan->up ? files->total - scan->outside - files->count : scan->outside;
    memset(&scan->win, 0, sizeof(scan->win));
    dt_files_scan_cancel(scan);
}
