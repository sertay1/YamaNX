#ifndef YAMANX_MTP_BRIDGE_H
#define YAMANX_MTP_BRIDGE_H

#include <stdint.h>
#include <stdbool.h>

typedef struct LIBMTP_mtpdevice_struct LIBMTP_mtpdevice_t;

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint32_t id;
    uint64_t max_capacity;
    uint64_t free_space;
    char description[256];
    char volume_id[256];
} ynx_mtp_storage_t;

typedef struct {
    uint32_t item_id;
    uint32_t parent_id;
    uint32_t storage_id;
    uint64_t filesize;
    bool is_folder;
    char filename[512];
} ynx_mtp_entry_t;

typedef int (*ynx_mtp_progress_cb)(uint64_t sent, uint64_t total, void *ctx);

void ynx_mtp_init_once(void);

/// Opens the first available MTP device in UNCACHED mode (fast for large Switch SD cards).
/// Writes human-readable device info into `out_device_name` (capacity `name_cap`) and error into `out_err` (`err_cap`).
LIBMTP_mtpdevice_t *ynx_mtp_open_first_uncached(char *out_device_name, int name_cap, char *out_err, int err_cap);

void ynx_mtp_close(LIBMTP_mtpdevice_t *dev);

/// Refreshes and copies up to `max_out` storages into `out_storages`. Returns count or -1 on error.
int ynx_mtp_list_storages(LIBMTP_mtpdevice_t *dev, ynx_mtp_storage_t *out_storages, int max_out);

/// Lists entries inside `(storage_id, parent_id)`. Pass `0xFFFFFFFF` (`LIBMTP_FILES_AND_FOLDERS_ROOT`) for root.
/// Allocates `*out_entries` with `calloc`; caller must free with `ynx_mtp_free_entries`.
/// Returns entry count (>= 0) or -1 on error.
int ynx_mtp_list_dir(LIBMTP_mtpdevice_t *dev,
                     uint32_t storage_id,
                     uint32_t parent_id,
                     ynx_mtp_entry_t **out_entries,
                     char *out_err,
                     int err_cap);

void ynx_mtp_free_entries(ynx_mtp_entry_t *entries);

/// Downloads object `item_id` to local filesystem path `local_path`. Returns 0 on success.
int ynx_mtp_download_file(LIBMTP_mtpdevice_t *dev,
                          uint32_t item_id,
                          const char *local_path,
                          ynx_mtp_progress_cb progress_cb,
                          void *ctx,
                          char *out_err,
                          int err_cap);

/// Uploads local file at `local_path` into `(storage_id, parent_id)` with name `remote_filename`.
/// Returns 0 on success, writing new object ID into `*out_new_id` if non-NULL.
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
                        int err_cap);

/// Creates a folder named `folder_name` under `(storage_id, parent_id)`.
/// Returns new folder ID (> 0) or 0 on failure.
uint32_t ynx_mtp_create_folder(LIBMTP_mtpdevice_t *dev,
                               uint32_t storage_id,
                               uint32_t parent_id,
                               const char *folder_name,
                               char *out_err,
                               int err_cap);

/// Deletes object `item_id` (file or empty folder). Returns 0 on success.
int ynx_mtp_delete_object(LIBMTP_mtpdevice_t *dev,
                          uint32_t item_id,
                          char *out_err,
                          int err_cap);

#ifdef __cplusplus
}
#endif

#endif /* YAMANX_MTP_BRIDGE_H */
