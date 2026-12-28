#pragma once
/*
 * The part of a folder that the desktop holds in memory. A folder can have
 * thousands of entries, and the Flipper lists them in no particular order, so
 * the desktop keeps DT_FILES_WINDOW neighbours of the sorted folder and lists
 * it again when the user gets near an end of those. Portable C, no RTOS.
 */
#include <stdbool.h>
#include <stdint.h>

#define DT_FILES_WINDOW 64

typedef struct {
    char* name; /* malloc'd, never cut short */
    uint32_t size;
    bool is_dir;
} dt_file_t;

typedef struct {
    dt_file_t item[DT_FILES_WINDOW]; /* sorted: folders first, then by name */
    int count;
    int before; /* entries of the folder that sort before item[0] */
    int total; /* entries of the whole folder */
} dt_files_t;

/* Collects a new window while a listing comes in. */
typedef struct {
    dt_files_t win;
    bool up; /* keep the last entries up to the anchor, not the first from it */
    dt_file_t anchor; /* name NULL: an end of the folder */
    int outside; /* entries on the other side of the anchor */
    bool out_of_memory;
} dt_files_scan_t;

int dt_file_compare(const dt_file_t* a, const dt_file_t* b);

void dt_files_clear(dt_files_t* files);

/*
 * up = false: the entries from the anchor on; up = true: those that lead up to
 * it, itself included. The anchor needn't exist. No anchor: the folder's first
 * or last entries.
 */
void dt_files_scan_begin(dt_files_scan_t* scan, bool up, const dt_file_t* anchor);
void dt_files_scan_add(dt_files_scan_t* scan, const char* name, bool is_dir, uint32_t size);
/* Replaces *files by what was collected. */
void dt_files_scan_end(dt_files_scan_t* scan, dt_files_t* files);
void dt_files_scan_cancel(dt_files_scan_t* scan);
