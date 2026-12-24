/* fdx - notebook.c: JSON-level .ipynb cell editing. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "notebook.h"
#include "util.h"
#include "ipc/json.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static JVal *source_array(const char *source) {
    JVal *arr = j_arr();
    const char *p = source ? source : "";
    while (*p) {
        const char *nl = strchr(p, '\n');
        if (nl) {
            char *line = xstrndup(p, (size_t)(nl - p) + 1);
            j_arr_add(arr, j_str(line));
            free(line);
            p = nl + 1;
        } else {
            j_arr_add(arr, j_str(p));
            break;
        }
    }
    return arr;
}

static long find_cell(JVal *cells, const char *cell_id, long cell_index) {
    if (cell_id && cell_id[0]) {
        for (size_t i = 0; i < cells->n; i++) {
            JVal *cell = cells->items[i];
            if (!strcmp(j_as_str(j_obj_get(cell, "id"), ""), cell_id))
                return (long)i;
        }
        return -1;
    }
    if (cell_index < 0 || (size_t)cell_index > cells->n)
        return -1;
    return cell_index;
}

static void array_insert(JVal *arr, size_t at, JVal *value) {
    if (at > arr->n) at = arr->n;
    if (arr->n == arr->cap) {
        arr->cap = arr->cap ? arr->cap * 2 : 8;
        arr->items = xrealloc(arr->items, arr->cap * sizeof *arr->items);
    }
    memmove(&arr->items[at + 1], &arr->items[at], (arr->n - at) * sizeof *arr->items);
    arr->items[at] = value;
    arr->n++;
}

static void array_remove(JVal *arr, size_t at) {
    j_free(arr->items[at]);
    memmove(&arr->items[at], &arr->items[at + 1], (arr->n - at - 1) * sizeof *arr->items);
    arr->n--;
}

static int write_atomic(const char *path, const char *data, size_t len,
                        mode_t mode, char *err, size_t errn) {
    char tmp[1100];
    snprintf(tmp, sizeof tmp, "%s.XXXXXX", path);
    int fd = mkstemp(tmp);
    if (fd < 0) {
        snprintf(err, errn, "could not create a temporary file next to %s: %s", path, strerror(errno));
        return -1;
    }
    if (fchmod(fd, mode & 0777) != 0) { /* keep the notebook's permissions */ }
    size_t done = 0;
    while (done < len) {
        ssize_t w = write(fd, data + done, len - done);
        if (w < 0) {
            if (errno == EINTR) continue;
            snprintf(err, errn, "write failed: %s", strerror(errno));
            close(fd);
            unlink(tmp);
            return -1;
        }
        done += (size_t)w;
    }
    if (fsync(fd) != 0 || close(fd) != 0 || rename(tmp, path) != 0) {
        snprintf(err, errn, "could not replace %s: %s", path, strerror(errno));
        unlink(tmp);
        return -1;
    }
    return 0;
}

int notebook_edit(const char *path, const char *cell_id, long cell_index,
                  const char *new_source, const char *cell_type,
                  NotebookMode mode, char *err, size_t errn) {
    if (err && errn) err[0] = 0;
    char *data = NULL;
    size_t len = 0;
    if (fs_read_file(path, &data, &len) != 0 || !data) {
        if (err && errn) snprintf(err, errn, "cannot read notebook %s", path ? path : "");
        free(data);
        return -1;
    }
    JVal *root = j_parse(data, len);
    free(data);
    if (!root || root->t != J_OBJ) {
        if (err && errn) snprintf(err, errn, "notebook is not a JSON object");
        j_free(root);
        return -1;
    }
    JVal *cells = j_obj_get(root, "cells");
    if (!cells || cells->t != J_ARR) {
        if (err && errn) snprintf(err, errn, "notebook has no cells array");
        j_free(root);
        return -1;
    }
    long at = find_cell(cells, cell_id, cell_index);
    if (at < 0) {
        if (err && errn) snprintf(err, errn, "no matching cell");
        j_free(root);
        return -1;
    }

    if (mode == NOTEBOOK_REPLACE) {
        if ((size_t)at >= cells->n) {
            if (err && errn) snprintf(err, errn, "cell index %ld is out of range", at);
            j_free(root);
            return -1;
        }
        JVal *cell = cells->items[at];
        j_obj_set(cell, "source", source_array(new_source));
    } else if (mode == NOTEBOOK_INSERT) {
        JVal *cell = j_obj();
        const char *type = cell_type && cell_type[0] ? cell_type : "code";
        j_obj_set(cell, "cell_type", j_str(type));
        char new_id[40];
        snprintf(new_id, sizeof new_id, "%lx%lx", (unsigned long)now_ms(), (unsigned long)getpid());
        j_obj_set(cell, "id", j_str(new_id));
        j_obj_set(cell, "metadata", j_obj());
        j_obj_set(cell, "source", source_array(new_source));
        if (!strcmp(type, "code")) {
            j_obj_set(cell, "execution_count", j_num(0));
            j_obj_set(cell, "outputs", j_arr());
        }
        /* cell_id means "after that cell"; an index inserts at the index
         * (index == len appends). */
        size_t pos = (cell_id && cell_id[0]) ? (size_t)at + 1 : (size_t)at;
        array_insert(cells, pos, cell);
    } else {
        if ((size_t)at >= cells->n) {
            if (err && errn) snprintf(err, errn, "cell index %ld is out of range", at);
            j_free(root);
            return -1;
        }
        array_remove(cells, (size_t)at);
    }

    char *dump = j_dump(root);
    j_free(root);
    if (!dump) {
        if (err && errn) snprintf(err, errn, "could not encode the notebook");
        return -1;
    }
    struct stat st;
    mode_t mode_bits = 0644;
    if (stat(path, &st) == 0) mode_bits = st.st_mode;
    int rc = write_atomic(path, dump, strlen(dump), mode_bits, err, errn);
    free(dump);
    return rc;
}
