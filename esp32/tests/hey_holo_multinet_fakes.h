// SPDX-License-Identifier: Apache-2.0
#pragma once
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>

#define CONFIG_SR_MN_EN_MULTINET5_SINGLE_RECOGNITION_QUANT8 1
#define CONFIG_MODEL_IN_FLASH 1
#define ESP_MN_PREFIX "mn"
#define ESP_MN_ENGLISH "en"
#define ESP_OK 0
#define PSA_SUCCESS 0
#define PSA_ALG_SHA_256 1
#define MALLOC_CAP_SPIRAM 1
#define MALLOC_CAP_8BIT 2
#define MALLOC_CAP_INTERNAL 4
#define ESP_LOGW log_fake
#define ESP_LOGE log_fake
#define ESP_LOGI log_fake
void log_fake(const char *,const char *,...);
typedef struct { const char *base_path, *partition_label; bool format_if_mount_failed; } esp_vfs_littlefs_conf_t;
#define ESP_PARTITION_TYPE_DATA 1
#define ESP_PARTITION_SUBTYPE_ANY 255
#define ESP_PARTITION_MMAP_DATA 0
typedef unsigned esp_partition_mmap_handle_t;
typedef struct { int subtype; bool readonly; size_t size; } esp_partition_t;
const esp_partition_t *esp_partition_find_first(int, int, const char *);
int esp_partition_mmap(const esp_partition_t *, size_t, size_t, int, const void **, esp_partition_mmap_handle_t *);
void esp_partition_munmap(esp_partition_mmap_handle_t);
typedef int srmodel_list_t;
typedef int model_iface_data_t;
typedef enum { ESP_MN_STATE_DETECTING, ESP_MN_STATE_DETECTED, ESP_MN_STATE_TIMEOUT } esp_mn_state_t;
typedef struct {int num, command_id[5]; float prob[5];} esp_mn_results_t;
typedef struct {int num;} esp_mn_error_t;
typedef struct {int command_id; char *string, *phonemes;} esp_mn_phrase_t;
typedef struct mn_node {esp_mn_phrase_t *phrase; struct mn_node *next;} esp_mn_node_t;
typedef struct {
    model_iface_data_t *(*create)(const char *, int);
    void (*destroy)(model_iface_data_t *);
    int (*get_samp_chunksize)(model_iface_data_t *), (*get_samp_rate)(model_iface_data_t *);
    int (*set_det_threshold)(model_iface_data_t *, float);
    void (*clean)(model_iface_data_t *);
    esp_mn_state_t (*detect)(model_iface_data_t *, int16_t *);
    esp_mn_results_t *(*get_results)(model_iface_data_t *);
    esp_mn_error_t *(*set_speech_commands)(model_iface_data_t *, esp_mn_node_t *);
} esp_mn_iface_t;
void *heap_caps_aligned_alloc(size_t,size_t,int);
static inline void *heap_caps_malloc(size_t size, int caps) { (void)caps; return malloc(size); }
size_t heap_caps_get_free_size(int);
size_t heap_caps_get_largest_free_block(int);
bool esp_littlefs_mounted(const char *);
int esp_vfs_littlefs_register(const esp_vfs_littlefs_conf_t *);
int psa_crypto_init(void);
int psa_hash_compute(int,const void *,size_t,uint8_t *,size_t,size_t *);
srmodel_list_t *get_static_srmodels(void), *srmodel_load(const void *);
char *esp_srmodel_filter(srmodel_list_t *,const char *, const char *);
char *get_model_base_path(void);
void set_model_base_path(const char *);
void esp_srmodel_deinit(srmodel_list_t *);
const esp_mn_iface_t *esp_mn_handle_from_name(const char *);
int esp_mn_commands_alloc(const esp_mn_iface_t *,model_iface_data_t *);
void esp_mn_commands_free(void);
int64_t esp_timer_get_time(void);
FILE *open_fake(const char *, const char *);

#define NS_FRAME_LENGTH_MS 10
typedef void *ns_handle_t;
static int fake_ns_instance;
static inline ns_handle_t ns_pro_create(int frame_length, int mode, int sample_rate)
{
    (void)frame_length; (void)mode; (void)sample_rate;
    return &fake_ns_instance;
}
static inline void ns_process(ns_handle_t inst, int16_t *indata, int16_t *outdata)
{
    (void)inst;
    for (int i = 0; i < 160; i++) outdata[i] = indata[i];
}
static inline void ns_destroy(ns_handle_t inst) { (void)inst; }
static inline void vTaskDelay(int ticks) { (void)ticks; }
