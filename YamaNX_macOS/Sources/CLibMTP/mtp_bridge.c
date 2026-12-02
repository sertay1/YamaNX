#include "mtp_bridge.h"
#include <libmtp.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

static bool g_mtp_initialized = false;

void ynx_mtp_init_once(void) {
    if (!g_mtp_initialized) {
        LIBMTP_Init();
        g_mtp_initialized = true;
    }
}

static void ynx_capture_error(LIBMTP_mtpdevice_t *dev, const char *fallback, char *out_err, int err_cap) {
    if (!out_err || err_cap <= 0) {
        if (dev) LIBMTP_Clear_Errorstack(dev);
        return;
    }
    out_err[0] = '\0';
    if (dev) {
        LIBMTP_error_t *stack = LIBMTP_Get_Errorstack(dev);
        if (stack && stack->error_text) {
            snprintf(out_err, (size_t)err_cap, "%s", stack->error_text);
        }
        LIBMTP_Clear_Errorstack(dev);
    }
    if (out_err[0] == '\0' && fallback) {
        snprintf(out_err, (size_t)err_cap, "%s", fallback);
    }
}

LIBMTP_mtpdevice_t *ynx_mtp_open_first_uncached(char *out_device_name, int name_cap, char *out_err, int err_cap) {
    ynx_mtp_init_once();
    if (out_device_name && name_cap > 0) out_device_name[0] = '\0';
    if (out_err && err_cap > 0) out_err[0] = '\0';

    LIBMTP_raw_device_t *raw_devices = NULL;
    int num_raw = 0;
    LIBMTP_error_number_t detect_rc = LIBMTP_Detect_Raw_Devices(&raw_devices, &num_raw);

    if (detect_rc == LIBMTP_ERROR_NO_DEVICE_ATTACHED || num_raw <= 0 || raw_devices == NULL) {
        if (raw_devices) free(raw_devices);
        if (out_err && err_cap > 0) {
            snprintf(out_err, (size_t)err_cap, "USB üzerinde bağlı MTP cihazı (Switch / DBI) bulunamadı.");
        }
        return NULL;
    }

    // Prefer Nintendo / Switch / DBI device if multiple MTP devices are attached
    int chosen_idx = 0;
    for (int i = 0; i < num_raw; i++) {
        uint16_t vid = raw_devices[i].device_entry.vendor_id;
        const char *prod = raw_devices[i].device_entry.product;
        const char *vend = raw_devices[i].device_entry.vendor;
        if (vid == 0x057E ||
            (prod && (strstr(prod, "Switch") || strstr(prod, "DBI") || strstr(prod, "Nintendo"))) ||
            (vend && strstr(vend, "Nintendo"))) {
            chosen_idx = i;
            break;
        }
    }

    LIBMTP_mtpdevice_t *dev = LIBMTP_Open_Raw_Device_Uncached(&raw_devices[chosen_idx]);
    if (!dev) {
        if (out_err && err_cap > 0) {
            snprintf(out_err, (size_t)err_cap,
                     "MTP cihazı algılandı (VID: 0x%04X, PID: 0x%04X) ancak USB oturumu açılamadı. Başka bir MTP uygulaması (Android File Transfer / OpenMTP / Önizleme) hattı kilitliyor olabilir.",
                     raw_devices[chosen_idx].device_entry.vendor_id,
                     raw_devices[chosen_idx].device_entry.product_id);
        }
        free(raw_devices);
        return NULL;
    }

    if (out_device_name && name_cap > 0) {
        char *friendly = LIBMTP_Get_Friendlyname(dev);
        char *model = LIBMTP_Get_Modelname(dev);
        if (friendly && friendly[0] != '\0') {
            snprintf(out_device_name, (size_t)name_cap, "%s", friendly);
        } else if (model && model[0] != '\0') {
            snprintf(out_device_name, (size_t)name_cap, "%s", model);
        } else if (raw_devices[chosen_idx].device_entry.product) {
            snprintf(out_device_name, (size_t)name_cap, "%s", raw_devices[chosen_idx].device_entry.product);
        } else {
            snprintf(out_device_name, (size_t)name_cap, "Nintendo Switch (DBI)");
        }
        if (friendly) free(friendly);
        if (model) free(model);
    }

    free(raw_devices);
    return dev;
}

void ynx_mtp_close(LIBMTP_mtpdevice_t *dev) {
    if (dev) {
        LIBMTP_Release_Device(dev);
    }
}

int ynx_mtp_list_storages(LIBMTP_mtpdevice_t *dev, ynx_mtp_storage_t *out_storages, int max_out) {
    if (!dev || !out_storages || max_out <= 0) return -1;
    LIBMTP_Clear_Errorstack(dev);

    // Refresh storage list
    LIBMTP_Get_Storage(dev, LIBMTP_STORAGE_SORTBY_NOTSORTED);

    int count = 0;
    for (LIBMTP_devicestorage_t *s = dev->storage; s != NULL && count < max_out; s = s->next) {
        out_storages[count].id = s->id;
        out_storages[count].max_capacity = s->MaxCapacity;
        out_storages[count].free_space = s->FreeSpaceInBytes;
        out_storages[count].description[0] = '\0';
        out_storages[count].volume_id[0] = '\0';
        if (s->StorageDescription) {
            snprintf(out_storages[count].description, sizeof(out_storages[count].description), "%s", s->StorageDescription);
        }
        if (s->VolumeIdentifier) {
            snprintf(out_storages[count].volume_id, sizeof(out_storages[count].volume_id), "%s", s->VolumeIdentifier);
        }
        count++;
    }
    LIBMTP_Clear_Errorstack(dev);
    return count;
}

int ynx_mtp_list_dir(LIBMTP_mtpdevice_t *dev,
                     uint32_t storage_id,
                     uint32_t parent_id,
                     ynx_mtp_entry_t **out_entries,
                     char *out_err,
                     int err_cap) {
    if (!dev || !out_entries) return -1;
    *out_entries = NULL;
    if (out_err && err_cap > 0) out_err[0] = '\0';
    LIBMTP_Clear_Errorstack(dev);

    LIBMTP_file_t *files = LIBMTP_Get_Files_And_Folders(dev, storage_id, parent_id);
    if (!files) {
        LIBMTP_error_t *err = LIBMTP_Get_Errorstack(dev);
        if (err != NULL) {
            ynx_capture_error(dev, "Klasör içeriği okunamadı", out_err, err_cap);
            return -1;
        }
        // Empty folder is valid and returns NULL with empty error stack
        return 0;
    }

    int total = 0;
    for (LIBMTP_file_t *cur = files; cur != NULL; cur = cur->next) {
        total++;
    }

    ynx_mtp_entry_t *arr = (ynx_mtp_entry_t *)calloc((size_t)total, sizeof(ynx_mtp_entry_t));
    if (!arr) {
        LIBMTP_file_t *cur = files;
        while (cur) {
            LIBMTP_file_t *nxt = cur->next;
            LIBMTP_destroy_file_t(cur);
            cur = nxt;
        }
        if (out_err && err_cap > 0) snprintf(out_err, (size_t)err_cap, "Bellek ayırma hatası");
        return -1;
    }

    int idx = 0;
    LIBMTP_file_t *cur = files;
    while (cur) {
        LIBMTP_file_t *nxt = cur->next;
        if (idx < total) {
            arr[idx].item_id = cur->item_id;
            arr[idx].parent_id = cur->parent_id;
            arr[idx].storage_id = cur->storage_id;
            arr[idx].filesize = cur->filesize;
            arr[idx].is_folder = (cur->filetype == LIBMTP_FILETYPE_FOLDER);
            if (cur->filename) {
                snprintf(arr[idx].filename, sizeof(arr[idx].filename), "%s", cur->filename);
            }
            idx++;
        }
        LIBMTP_destroy_file_t(cur);
        cur = nxt;
    }

    LIBMTP_Clear_Errorstack(dev);
    *out_entries = arr;
    return idx;
}

void ynx_mtp_free_entries(ynx_mtp_entry_t *entries) {
    if (entries) free(entries);
}

typedef struct {
    ynx_mtp_progress_cb cb;
    void *ctx;
} ynx_prog_wrap_t;

static int ynx_libmtp_prog_thunk(uint64_t const sent, uint64_t const total, void const * const data) {
    if (!data) return 0;
    const ynx_prog_wrap_t *w = (const ynx_prog_wrap_t *)data;
    if (!w->cb) return 0;
    return w->cb(sent, total, w->ctx);
}

int ynx_mtp_download_file(LIBMTP_mtpdevice_t *dev,
                          uint32_t item_id,
                          const char *local_path,
                          ynx_mtp_progress_cb progress_cb,
                          void *ctx,
                          char *out_err,
                          int err_cap) {
    if (!dev || !local_path) return -1;
    LIBMTP_Clear_Errorstack(dev);

    ynx_prog_wrap_t wrap = { .cb = progress_cb, .ctx = ctx };
    int rc = LIBMTP_Get_File_To_File(dev, item_id, local_path,
                                     progress_cb ? ynx_libmtp_prog_thunk : NULL,
                                     progress_cb ? &wrap : NULL);
    if (rc != 0) {
        ynx_capture_error(dev, "MTP üzerinden dosya indirilemedi", out_err, err_cap);
        return -1;
    }
    LIBMTP_Clear_Errorstack(dev);
    return 0;
}

int ynx_mtp_upload_file(LIBMTP_mtpdevice_t *dev,
                        uint32_t storage_id,
                        uint32_t parent_id,
                        const char *remote_filename,
                        const char *local_path,
                        uint64_t file_size,
                        ynx_mtp_progress_cb progress_cb,
                        void *ctx,
                        uint32_t *out_new_id,
                        char *out_err,
                        int err_cap) {
    if (!dev || !remote_filename || !local_path) return -1;
    LIBMTP_Clear_Errorstack(dev);

    LIBMTP_file_t *meta = LIBMTP_new_file_t();
    if (!meta) {
        if (out_err && err_cap > 0) snprintf(out_err, (size_t)err_cap, "MTP dosya meta verisi oluşturulamadı");
        return -1;
    }
    meta->filename = strdup(remote_filename);
    meta->filesize = file_size;
    meta->parent_id = parent_id;
    meta->storage_id = storage_id;
    meta->filetype = LIBMTP_FILETYPE_UNKNOWN;

    ynx_prog_wrap_t wrap = { .cb = progress_cb, .ctx = ctx };
    int rc = LIBMTP_Send_File_From_File(dev, local_path, meta,
                                        progress_cb ? ynx_libmtp_prog_thunk : NULL,
                                        progress_cb ? &wrap : NULL);
    if (rc != 0) {
        ynx_capture_error(dev, "MTP üzerinden dosya Switch'e gönderilemedi", out_err, err_cap);
        LIBMTP_destroy_file_t(meta);
        return -1;
    }

    if (out_new_id) {
        *out_new_id = meta->item_id;
    }
    LIBMTP_destroy_file_t(meta);
    LIBMTP_Clear_Errorstack(dev);
    return 0;
}

uint32_t ynx_mtp_create_folder(LIBMTP_mtpdevice_t *dev,
                               uint32_t storage_id,
                               uint32_t parent_id,
                               const char *folder_name,
                               char *out_err,
                               int err_cap) {
    if (!dev || !folder_name) return 0;
    LIBMTP_Clear_Errorstack(dev);

    char *mutable_name = strdup(folder_name);
    if (!mutable_name) return 0;

    uint32_t new_id = LIBMTP_Create_Folder(dev, mutable_name, parent_id, storage_id);
    free(mutable_name);

    if (new_id == 0) {
        ynx_capture_error(dev, "MTP üzerinde klasör oluşturulamadı", out_err, err_cap);
        return 0;
    }
    LIBMTP_Clear_Errorstack(dev);
    return new_id;
}

int ynx_mtp_delete_object(LIBMTP_mtpdevice_t *dev,
                          uint32_t item_id,
                          char *out_err,
                          int err_cap) {
    if (!dev || item_id == 0) return -1;
    LIBMTP_Clear_Errorstack(dev);

    int rc = LIBMTP_Delete_Object(dev, item_id);
    if (rc != 0) {
        ynx_capture_error(dev, "MTP nesnesi silinemedi", out_err, err_cap);
        return -1;
    }
    LIBMTP_Clear_Errorstack(dev);
    return 0;
}
