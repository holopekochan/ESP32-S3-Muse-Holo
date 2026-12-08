// SPDX-License-Identifier: Apache-2.0
#include "ww_mn_archive.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_vfs.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "psa/crypto.h"

typedef struct {
    const char *path;
    long start;
    long size;
} archive_file_t;

/* Entries in the pinned upstream MN5Q8 v2 pack. A different pack cannot
 * enter the VFS, even if it has the same lengths or filenames. */
static const archive_file_t files[] = {
    {"/mn5q8_en/mn5q8_index", 160, 1536},
    {"/mn5q8_en/mn5q8_data", 1696, 2175501},
    {"/mn5q8_en/_MODEL_INFO_", 2177197, 27},
};
_Static_assert(2177197 + 27 == WW_MN_ARCHIVE_BYTES, "model archive layout");

typedef struct {
    const archive_file_t *file;
    long pos;
} archive_fd_t;

static struct {
    FILE *archive;
    archive_fd_t descriptors[8];
    StaticSemaphore_t mutex_storage;
    SemaphoreHandle_t mutex;
} view;

static const archive_file_t *find_file(const char *path)
{
    for (size_t i = 0; i < sizeof(files) / sizeof(files[0]); ++i)
        if (strcmp(path, files[i].path) == 0) return &files[i];
    return NULL;
}

static archive_fd_t *descriptor(int fd)
{
    if ((unsigned)fd < sizeof(view.descriptors) / sizeof(view.descriptors[0]) && view.descriptors[fd].file)
        return &view.descriptors[fd];
    errno = EBADF;
    return NULL;
}

static int file_open(void *ctx, const char *path, int flags, int mode)
{
    (void)ctx; (void)mode;
    if ((flags & O_ACCMODE) != O_RDONLY || (flags & (O_CREAT | O_TRUNC | O_APPEND))) {
        errno = EROFS;
        return -1;
    }
    const archive_file_t *file = find_file(path);
    if (!file) { errno = ENOENT; return -1; }
    xSemaphoreTake(view.mutex, portMAX_DELAY);
    int result = -1;
    for (size_t i = 0; i < sizeof(view.descriptors) / sizeof(view.descriptors[0]); ++i) {
        if (!view.descriptors[i].file) {
            view.descriptors[i] = (archive_fd_t){.file=file};
            result = (int)i;
            break;
        }
    }
    xSemaphoreGive(view.mutex);
    if (result < 0) errno = EMFILE;
    return result;
}

static int file_close(void *ctx, int fd)
{
    (void)ctx;
    xSemaphoreTake(view.mutex, portMAX_DELAY);
    archive_fd_t *entry = descriptor(fd);
    if (entry) entry->file = NULL;
    xSemaphoreGive(view.mutex);
    return entry ? 0 : -1;
}

static ssize_t file_read(void *ctx, int fd, void *dst, size_t count)
{
    (void)ctx;
    xSemaphoreTake(view.mutex, portMAX_DELAY);
    archive_fd_t *entry = descriptor(fd);
    ssize_t result = -1;
    if (entry) {
        size_t left = (size_t)(entry->file->size - entry->pos);
        if (count > left) count = left;
        if (!count) result = 0;
        else if (fseek(view.archive, entry->file->start + entry->pos, SEEK_SET) == 0) {
            size_t n = fread(dst, 1, count, view.archive);
            if (n) { entry->pos += (long)n; result = (ssize_t)n; }
            else errno = EIO;
        }
    }
    xSemaphoreGive(view.mutex);
    return result;
}

static off_t file_seek(void *ctx, int fd, off_t offset, int whence)
{
    (void)ctx;
    xSemaphoreTake(view.mutex, portMAX_DELAY);
    archive_fd_t *entry = descriptor(fd);
    off_t result = -1;
    if (entry) {
        long base = whence == SEEK_SET ? 0 : whence == SEEK_CUR ? entry->pos :
                    whence == SEEK_END ? entry->file->size : -1;
        if (base < 0 || offset < -base || offset > entry->file->size - base) errno = EINVAL;
        else { entry->pos = base + offset; result = entry->pos; }
    }
    xSemaphoreGive(view.mutex);
    return result;
}

static int file_fstat(void *ctx, int fd, struct stat *st)
{
    (void)ctx;
    xSemaphoreTake(view.mutex, portMAX_DELAY);
    archive_fd_t *entry = descriptor(fd);
    if (entry) {
        memset(st, 0, sizeof(*st));
        st->st_mode = S_IFREG | 0444;
        st->st_size = entry->file->size;
    }
    xSemaphoreGive(view.mutex);
    return entry ? 0 : -1;
}

static bool verified(FILE *fp, const uint8_t expected[32])
{
    uint8_t *chunk = heap_caps_malloc(1024, MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA | MALLOC_CAP_8BIT);
    if (!chunk) return false;
    psa_hash_operation_t operation = PSA_HASH_OPERATION_INIT;
    bool ok = psa_crypto_init() == PSA_SUCCESS && psa_hash_setup(&operation, PSA_ALG_SHA_256) == PSA_SUCCESS;
    size_t remaining = WW_MN_ARCHIVE_BYTES;
    while (ok && remaining) {
        size_t n = remaining < 1024 ? remaining : 1024;
        ok = fread(chunk, 1, n, fp) == n && psa_hash_update(&operation, chunk, n) == PSA_SUCCESS;
        remaining -= n;
    }
    uint8_t digest[32];
    size_t length = 0;
    ok = ok && fgetc(fp) == EOF && !ferror(fp) &&
         psa_hash_finish(&operation, digest, sizeof(digest), &length) == PSA_SUCCESS &&
         length == sizeof(digest) && memcmp(digest, expected, sizeof(digest)) == 0;
    psa_hash_abort(&operation);
    heap_caps_free(chunk);
    return ok;
}

bool ww_mn_archive_open(const char *path, const uint8_t expected_sha256[32])
{
    if (view.archive) return false;
    FILE *fp = fopen(path, "rb");
    if (!fp || !verified(fp, expected_sha256)) {
        if (fp) fclose(fp);
        return false;
    }
    /* Keep this same read-only LittleFS handle through inference, so a rename
     * cannot substitute a different file between hashing and tensor reads. */
    if (!view.mutex) view.mutex = xSemaphoreCreateMutexStatic(&view.mutex_storage);
    view.archive = fp;
    static const esp_vfs_t ops = {
        .flags = ESP_VFS_FLAG_CONTEXT_PTR | ESP_VFS_FLAG_READONLY_FS,
        .open_p = file_open, .read_p = file_read, .lseek_p = file_seek,
        .close_p = file_close, .fstat_p = file_fstat,
    };
    if (esp_vfs_register(WW_MN_VFS_ROOT, &ops, NULL) != ESP_OK) {
        fclose(fp);
        view.archive = NULL;
        return false;
    }
    return true;
}

void ww_mn_archive_close(void)
{
    if (!view.archive) return;
    esp_vfs_unregister(WW_MN_VFS_ROOT);
    xSemaphoreTake(view.mutex, portMAX_DELAY);
    fclose(view.archive);
    view.archive = NULL;
    memset(view.descriptors, 0, sizeof(view.descriptors));
    xSemaphoreGive(view.mutex);
}
