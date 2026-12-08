// SPDX-License-Identifier: Apache-2.0
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <sys/types.h>

typedef int StaticSemaphore_t;
typedef int *SemaphoreHandle_t;
#define portMAX_DELAY 0
static inline SemaphoreHandle_t xSemaphoreCreateMutexStatic(StaticSemaphore_t *p) {return p;}
static inline void xSemaphoreTake(SemaphoreHandle_t p,int t) {(void)p;(void)t;}
static inline void xSemaphoreGive(SemaphoreHandle_t p) {(void)p;}
#define MALLOC_CAP_INTERNAL 1
#define MALLOC_CAP_DMA 2
#define MALLOC_CAP_8BIT 4
static inline void *heap_caps_malloc(size_t n,int caps) {(void)caps;return malloc(n);}
#define heap_caps_free free
#define ESP_OK 0
#define ESP_VFS_FLAG_CONTEXT_PTR 1
#define ESP_VFS_FLAG_READONLY_FS 2
typedef struct {
    int flags;
    int (*open_p)(void *,const char *,int,int);
    ssize_t (*read_p)(void *,int,void *,size_t);
    off_t (*lseek_p)(void *,int,off_t,int);
    int (*close_p)(void *,int);
    int (*fstat_p)(void *,int,struct stat *);
} esp_vfs_t;
int esp_vfs_register(const char *,const esp_vfs_t *,void *);
int esp_vfs_unregister(const char *);
typedef size_t psa_hash_operation_t;
#define PSA_HASH_OPERATION_INIT 0
#define PSA_SUCCESS 0
#define PSA_ALG_SHA_256 1
static inline int psa_crypto_init(void) {return 0;}
int psa_hash_setup(psa_hash_operation_t *,int);
int psa_hash_update(psa_hash_operation_t *,const uint8_t *,size_t);
int psa_hash_finish(psa_hash_operation_t *,uint8_t *,size_t,size_t *);
static inline int psa_hash_abort(psa_hash_operation_t *p) {(void)p;return 0;}
