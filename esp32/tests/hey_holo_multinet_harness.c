// SPDX-License-Identifier: Apache-2.0
#include "hey_holo_multinet_fakes.h"
#include <assert.h>
#include <stdlib.h>
#include <string.h>

#define fopen open_fake
#include "ww_runner_multinet.c"
#undef fopen

static int created, destroyed, registered, cleaned, blocks;
static int64_t clock_us;
static bool verified = true, accept = true, no_grammar_result, registered_model;
static int native_model;
static bool has_partition, map_fails, mapped;
static unsigned files_read;
static bool file_backed, allow_mount=true;
bool muse_model_files_mount(void) {return allow_mount;}
static const char *base_path="/srmodel";
char *get_model_base_path(void) {return (char *)base_path;}
void set_model_base_path(const char *p) {base_path=p;}
bool ww_mn_archive_open(const char *p,const uint8_t digest[32]) {
    assert(!file_backed && !strcmp(p,path) && !memcmp(digest,model_sha256,32));
    ++files_read;
    return file_backed=verified;
}
void ww_mn_archive_close(void) {assert(file_backed && !registered);file_backed=false;}
static esp_partition_t partition = {.subtype=0x4e, .readonly=true, .size=MODEL_BYTES};
const esp_partition_t *esp_partition_find_first(int type,int subtype,const char *label) {
    assert(type==ESP_PARTITION_TYPE_DATA && subtype==ESP_PARTITION_SUBTYPE_ANY && !strcmp(label,"holo_model"));
    return has_partition ? &partition : NULL;
}
int esp_partition_mmap(const esp_partition_t *part,size_t off,size_t n,int mode,const void **ptr,esp_partition_mmap_handle_t *handle) {
    assert(part==&partition && off==0 && n==MODEL_BYTES && mode==ESP_PARTITION_MMAP_DATA && !mapped);
    if (map_fails) return -1;
    *ptr=&native_model; *handle=0; mapped=true; return 0;
}
void esp_partition_munmap(esp_partition_mmap_handle_t handle) {
    assert(!handle && mapped && !registered_model && !registered);
    mapped=false;
}
static size_t external_free=5000000, internal_free=100000, external_block=5000000;
static int16_t sequence;
static bool check_sequence=true;
static esp_mn_results_t result = {.num=1, .command_id={1}, .prob={0.95f}};
static esp_mn_state_t next_state = ESP_MN_STATE_DETECTED;
void log_fake(const char *tag,const char *fmt,...) { (void)tag; (void)fmt; }
FILE *open_fake(const char *path_name, const char *mode) {
    assert(!strcmp(path_name,path) && !strcmp(mode,"rb"));
    ++files_read; FILE *f=tmpfile(); assert(f && fseek(f,MODEL_BYTES-1,SEEK_SET)==0);
    assert(fputc(0,f)!=EOF); rewind(f); return f;
}
bool esp_littlefs_mounted(const char *label) { return strcmp(label,"files")==0; }
int esp_vfs_littlefs_register(const esp_vfs_littlefs_conf_t *c) { assert(!c->format_if_mount_failed); return 0; }
size_t heap_caps_get_free_size(int caps) { return caps == MALLOC_CAP_SPIRAM ? external_free : internal_free; }
size_t heap_caps_get_largest_free_block(int caps) { return caps == MALLOC_CAP_SPIRAM ? external_block : internal_free; }
void *heap_caps_aligned_alloc(size_t align,size_t size,int caps) { assert(align==16 && caps==3); return malloc(size); }
int psa_crypto_init(void) {return 0;}
int psa_hash_compute(int alg,const void *data,size_t len,uint8_t *digest,size_t cap,size_t *n) {
    assert(alg==1 && data && len==MODEL_BYTES && cap==32); memcpy(digest,model_sha256,32);
    if (!verified) digest[0] ^= 1;
    *n=32; return 0;
}
srmodel_list_t *get_static_srmodels(void) {return registered_model ? &native_model : NULL;}
srmodel_list_t *srmodel_load(const void *ptr) { assert(ptr && !registered_model); registered_model=true; return &native_model; }
char *esp_srmodel_filter(srmodel_list_t *s,const char *a,const char *b) {assert(s && !strcmp(a,"mn") && !strcmp(b,"en"));return "mn5q8_en";}
void esp_srmodel_deinit(srmodel_list_t *s) {assert(s && registered_model); registered_model=false;}
static model_iface_data_t *create(const char *name,int ms) {assert(!strcmp(name,"mn5q8_en") && ms>0); ++created; return &native_model;}
static void destroy(model_iface_data_t *m) {assert(m); if (registered) esp_mn_commands_free(); ++destroyed;}
static int chunk(model_iface_data_t *m) {assert(m);return 4;}
static int rate(model_iface_data_t *m) {assert(m);return 16000;}
static int threshold(model_iface_data_t *m,float t) {assert(m && t==0.9f);return 0;}
static void clean(model_iface_data_t *m) {assert(m);++cleaned;}
static esp_mn_state_t detect(model_iface_data_t *m,int16_t *pcm) {
    assert(m && registered);
    if (check_sequence) for(int i=0;i<4;++i) assert(pcm[i]==sequence++);
    ++blocks;return next_state;
}
static esp_mn_results_t *results(model_iface_data_t *m) {assert(m);return &result;}
static esp_mn_error_t *set_grammar(model_iface_data_t *engine, esp_mn_node_t *head) {
    static esp_mn_error_t result;
    assert(engine && registered && head && !head->phrase && head->next);
    esp_mn_phrase_t *phrase=head->next->phrase;
    assert(phrase && phrase->command_id==1 && !strcmp(phrase->string,"hd hbLb") && !strcmp(phrase->phonemes,"hd hbLb"));
    result.num=accept ? 0 : 1;
    return no_grammar_result ? NULL : &result;
}
static const esp_mn_iface_t api={create,destroy,chunk,rate,threshold,clean,detect,results,set_grammar};
const esp_mn_iface_t *esp_mn_handle_from_name(const char *name) {assert(!strcmp(name,"mn5q8_en"));return &api;}
int esp_mn_commands_alloc(const esp_mn_iface_t *i,model_iface_data_t *m) {assert(i==&api && m);registered=1;return 0;}
void esp_mn_commands_free(void) {assert(registered);registered=0;}
int64_t esp_timer_get_time(void) {return clock_us;}
int main(void) {
    ww_config_t cfg={.sample_rate_hz=16000,.start_paused=true,.sensitivity=WW_SENSITIVITY_DEFAULT};
    static int16_t samples[640];for(int i=0;i<640;i++) samples[i]=i;
    ww_runner_t *r=ww_runner_create(&cfg);assert(r && !r->file_backed && !r->engine);
    ww_runner_set_listening(r,true);assert(ww_runner_ok(r) && r->file_backed);
    assert(ww_runner_feed(r,samples,100)==WW_EVENT_NONE && blocks==0);
    assert(ww_runner_feed(r,samples+100,60)==WW_EVENT_WAKE && blocks==40);
    ww_runner_set_suppressed(r,true);
    assert(ww_runner_ok(r) && !r->file_backed && !r->engine && !r->chunk && !registered_model && !registered);
    assert(ww_runner_feed(r,samples,160)==WW_EVENT_NONE);
    ww_runner_set_suppressed(r,false);
    assert(ww_runner_feed(r,samples+160,160)==WW_EVENT_NONE);
    clock_us=2000001;
    assert(ww_runner_feed(r,samples+320,160)==WW_EVENT_WAKE);
    next_state=ESP_MN_STATE_TIMEOUT;
    assert(ww_runner_feed(r,samples+480,160)==WW_EVENT_NONE && blocks==160);
    ww_runner_set_listening(r,false);assert(!r->file_backed && !r->engine);
    verified=false;ww_runner_set_listening(r,true);assert(!ww_runner_ok(r) && !registered_model && !r->file_backed);
    ww_runner_set_listening(r,false);verified=true;accept=false;ww_runner_set_listening(r,true);
    assert(!ww_runner_ok(r) && !registered_model && !r->file_backed && !registered);
    ww_runner_destroy(r);
    cfg.start_paused=false; accept=true; no_grammar_result=true;
    r=ww_runner_create(&cfg);assert(!ww_runner_ok(r) && !file_backed && !registered_model && !registered);
    ww_runner_destroy(r); no_grammar_result=false;
    assert(created==destroyed && cleaned>=5);
    cfg.start_paused=false; verified=false; accept=true;
    r=ww_runner_create(&cfg); assert(r && !ww_runner_ok(r) && !registered_model);
    verified=true;
    ww_runner_reset(r); assert(!ww_runner_ok(r));
    clock_us+=30000001; ww_runner_retry_if_due(r); assert(ww_runner_ok(r));
    ww_runner_destroy(r); assert(created==destroyed && !registered_model);
    int before=created;
    internal_free=32000; r=ww_runner_create(&cfg);
    assert(r && !ww_runner_ok(r) && created==before && !r->file_backed);
    internal_free=100000; external_free=2000000; clock_us+=30000001;
    ww_runner_retry_if_due(r); assert(!ww_runner_ok(r) && created==before);
    external_free=5000000; external_block=150000; clock_us+=30000001;
    ww_runner_retry_if_due(r); assert(!ww_runner_ok(r) && created==before);
    external_block=5000000; clock_us+=30000001;
    ww_runner_retry_if_due(r); assert(ww_runner_ok(r) && created==before+1);
    ww_runner_destroy(r);
    unsigned before_blocked=files_read;
    allow_mount=false; r=ww_runner_create(&cfg);
    assert(!ww_runner_ok(r) && !file_backed && files_read==before_blocked);
    ww_runner_destroy(r); allow_mount=true;
    unsigned reads=files_read;
    has_partition=true; external_free=3000000; external_block=200000;
    r=ww_runner_create(&cfg); assert(ww_runner_ok(r) && mapped && !r->file_backed && files_read==reads);
    ww_runner_set_suppressed(r,true); assert(!mapped);
    ww_runner_set_suppressed(r,false); assert(mapped && ww_runner_ok(r));
    ww_runner_destroy(r); assert(!mapped && files_read==reads);
    verified=false; r=ww_runner_create(&cfg); assert(!ww_runner_ok(r) && !mapped);
    ww_runner_destroy(r); verified=true;
    map_fails=true; r=ww_runner_create(&cfg); assert(!ww_runner_ok(r) && !mapped);
    ww_runner_destroy(r); map_fails=false;
    partition.readonly=false; r=ww_runner_create(&cfg); assert(!ww_runner_ok(r) && !mapped);
    ww_runner_destroy(r); partition.readonly=true;
    partition.subtype=0x4d; r=ww_runner_create(&cfg); assert(!ww_runner_ok(r) && !mapped);
    ww_runner_destroy(r); partition.subtype=MODEL_SUBTYPE;
    partition.size=MODEL_BYTES-1; r=ww_runner_create(&cfg); assert(!ww_runner_ok(r) && !mapped);
    ww_runner_destroy(r); assert(files_read==reads);
    has_partition=false; external_free=5000000; external_block=5000000;
    check_sequence=false; next_state=ESP_MN_STATE_DETECTING;
    r=ww_runner_create(&cfg); assert(ww_runner_ok(r));
    int16_t voice[320], silence[320]={0}; for(int i=0;i<320;i++) voice[i]=1024;
    int pauses=cleaned;
    for(int i=0;i<60;i++) ww_runner_feed(r,silence,320);
    assert(cleaned==pauses);
    ww_runner_feed(r,voice,320);
    for(int i=0;i<49;i++) ww_runner_feed(r,silence,320);
    assert(cleaned==pauses);
    ww_runner_feed(r,voice,320); /* a syllable interrupts the pause */
    for(int i=0;i<49;i++) ww_runner_feed(r,silence,320);
    assert(cleaned==pauses);
    ww_runner_feed(r,silence,320);
    assert(cleaned==pauses+1);
    for(int i=0;i<100;i++) ww_runner_feed(r,silence,320);
    assert(cleaned==pauses+1);
    ww_runner_destroy(r);
    return 0;
}
