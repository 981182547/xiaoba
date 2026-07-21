/*
 * SPDX-FileCopyrightText: 2022-2025 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <string.h>
#include <stdio.h>
#include <stdbool.h>
#include <sys/stat.h>
#include "esp_err.h"
#include "esp_log.h"
#include "esp_check.h"
#include <spi_flash_mmap.h>
#include <esp_attr.h>
#include <esp_partition.h>
#include "esp_ota_ops.h"
#include "esp_image_format.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "esp_mmap_assets.h"

static const char *TAG = "mmap_assets";

#define ASSETS_FILE_NUM_OFFSET  0
#define ASSETS_CHECKSUM_OFFSET  4
#define ASSETS_TABLE_LEN        8
#define ASSETS_TABLE_OFFSET     12

#define ASSETS_MMAP_HEADER_MAGIC           0x50414D4D
#define ASSETS_MMAP_HEADER_SIZE            32
#define ASSETS_MMAP_NAME_LEN_OFFSET        8
#define ASSETS_MMAP_FILE_NUM_OFFSET        12
#define ASSETS_MMAP_CHECKSUM_OFFSET        16
#define ASSETS_MMAP_TABLE_LEN_OFFSET       20

#define ASSETS_FILE_MAGIC_HEAD  0x5A5A
#define ASSETS_FILE_MAGIC_LEN   2

/**
 * @brief Asset table structure, contains detailed information for each asset.
 */
#pragma pack(1)
typedef struct {
    char asset_name[CONFIG_MMAP_FILE_NAME_LENGTH];  /*!< Name of the asset */
    uint32_t asset_size;          /*!< Size of the asset */
    uint32_t asset_offset;        /*!< Offset of the asset */
    uint16_t asset_width;         /*!< Width of the asset */
    uint16_t asset_height;        /*!< Height of the asset */
} mmap_assets_table_t;
#pragma pack()

typedef struct {
    const char *asset_mem;
    const mmap_assets_table_t *table;
} mmap_assets_item_t;

typedef struct {
    uint32_t table_offset;
    uint32_t data_offset;
    uint32_t entry_size;
    uint32_t name_length;
    int stored_files;
    uint32_t stored_len;
    uint32_t stored_chksum;
} mmap_assets_format_t;

typedef struct {
    FILE *file_handle;                      /*!< File handle when using file system */
    esp_partition_mmap_handle_t *mmap_handle;
    const esp_partition_t *partition;
    mmap_assets_item_t *item;
    int max_asset;
    SemaphoreHandle_t mutex;          /*!< Mutex for file operations thread safety */
    struct {
        unsigned int mmap_enable: 1;        /*!< Flag to indicate if memory-mapped I/O is enabled */
        unsigned int use_fs: 1;             /*!< Flag to indicate if using file system instead of partition */
        unsigned int reserved: 30;          /*!< Reserved for future use */
    } flags;
    int stored_files;
} mmap_assets_t;

static uint32_t compute_checksum(const uint8_t *data, uint32_t length)
{
    uint32_t checksum = 0;
    for (uint32_t i = 0; i < length; i++) {
        checksum += data[i];
    }
    return checksum & 0xFFFF;
}

static uint16_t mmap_assets_read_u16(const uint8_t *data)
{
    uint16_t value;
    memcpy(&value, data, sizeof(value));
    return value;
}

static uint32_t mmap_assets_read_u32(const uint8_t *data)
{
    uint32_t value;
    memcpy(&value, data, sizeof(value));
    return value;
}

static void mmap_assets_parse_format(const uint8_t *header, mmap_assets_format_t *format)
{
    uint32_t magic = mmap_assets_read_u32(header);

    if (magic == ASSETS_MMAP_HEADER_MAGIC) {
        format->name_length = mmap_assets_read_u32(header + ASSETS_MMAP_NAME_LEN_OFFSET);
        format->stored_files = (int)mmap_assets_read_u32(header + ASSETS_MMAP_FILE_NUM_OFFSET);
        format->stored_chksum = mmap_assets_read_u32(header + ASSETS_MMAP_CHECKSUM_OFFSET);
        format->stored_len = mmap_assets_read_u32(header + ASSETS_MMAP_TABLE_LEN_OFFSET);
        format->table_offset = ASSETS_MMAP_HEADER_SIZE;
        format->entry_size = format->name_length + sizeof(uint32_t) + sizeof(uint32_t) + sizeof(uint16_t) + sizeof(uint16_t);
        format->data_offset = format->table_offset + format->entry_size * format->stored_files;
        return;
    }

    format->name_length = CONFIG_MMAP_FILE_NAME_LENGTH;
    format->stored_files = (int)mmap_assets_read_u32(header + ASSETS_FILE_NUM_OFFSET);
    format->stored_chksum = mmap_assets_read_u32(header + ASSETS_CHECKSUM_OFFSET);
    format->stored_len = mmap_assets_read_u32(header + ASSETS_TABLE_LEN);
    format->table_offset = ASSETS_TABLE_OFFSET;
    format->entry_size = sizeof(mmap_assets_table_t);
    format->data_offset = format->table_offset + format->entry_size * format->stored_files;
}

static void mmap_assets_parse_table_entry(const uint8_t *entry, const mmap_assets_format_t *format, mmap_assets_table_t *table)
{
    uint32_t name_copy_len = format->name_length;

    if (name_copy_len >= sizeof(table->asset_name)) {
        name_copy_len = sizeof(table->asset_name) - 1;
    }

    memset(table, 0, sizeof(*table));
    memcpy(table->asset_name, entry, name_copy_len);
    table->asset_size = mmap_assets_read_u32(entry + format->name_length);
    table->asset_offset = mmap_assets_read_u32(entry + format->name_length + sizeof(uint32_t));
    table->asset_width = mmap_assets_read_u16(entry + format->name_length + sizeof(uint32_t) + sizeof(uint32_t));
    table->asset_height = mmap_assets_read_u16(entry + format->name_length + sizeof(uint32_t) + sizeof(uint32_t) + sizeof(uint16_t));
}

static bool mmap_assets_format_is_valid(const mmap_assets_format_t *format)
{
    return format->stored_files > 0 &&
           format->name_length > 0 &&
           format->entry_size <= sizeof(mmap_assets_table_t) &&
           format->data_offset <= format->table_offset + format->stored_len;
}

esp_err_t mmap_assets_new(const mmap_assets_config_t *config, mmap_assets_handle_t *ret_item)
{
    esp_err_t ret = ESP_OK;
    const void *root = NULL;
    mmap_assets_item_t *item = NULL;
    mmap_assets_t *map_asset = NULL;
    esp_partition_mmap_handle_t *mmap_handle = NULL;

    ESP_GOTO_ON_FALSE(config && ret_item, ESP_ERR_INVALID_ARG, err, TAG, "invalid argument");

    map_asset = (mmap_assets_t *)calloc(1, sizeof(mmap_assets_t));
    ESP_GOTO_ON_FALSE(map_asset, ESP_ERR_NO_MEM, err, TAG, "no mem for map_asset handle");

    // Initialize mutex for thread safety
    map_asset->mutex = xSemaphoreCreateMutex();
    ESP_GOTO_ON_FALSE(map_asset->mutex, ESP_ERR_NO_MEM, err, TAG, "no mem for mutex");

    map_asset->flags.use_fs = config->flags.use_fs;
    map_asset->flags.mmap_enable = config->flags.mmap_enable;

    if (config->flags.use_fs) {

        FILE *fp = fopen(config->partition_label, "rb");
        ESP_GOTO_ON_FALSE(fp, ESP_ERR_NOT_FOUND, err, TAG, "Can not open file \"%s\"", config->partition_label);
        map_asset->file_handle = fp;
        map_asset->flags.mmap_enable = 0;
    } else {
        const esp_partition_t *running = esp_ota_get_running_partition();
        ESP_GOTO_ON_FALSE(running, ESP_ERR_NOT_FOUND, err, TAG, "Can not find running partition");

        const esp_partition_t *partition = esp_partition_find_first(ESP_PARTITION_TYPE_ANY, ESP_PARTITION_SUBTYPE_ANY, config->partition_label);
        ESP_GOTO_ON_FALSE(partition, ESP_ERR_NOT_FOUND, err, TAG, "Can not find \"%s\" in partition table", config->partition_label);
        map_asset->partition = partition;
    }

    mmap_assets_format_t format = {0};
    uint32_t calculated_checksum = 0;

    uint32_t offset = 0;
    uint32_t size = 0;

    if (map_asset->flags.use_fs) {
        offset = 0;

        fseek(map_asset->file_handle, 0, SEEK_END);
        size = ftell(map_asset->file_handle);
        fseek(map_asset->file_handle, 0, SEEK_SET);
    } else {
        const esp_partition_t *partition = map_asset->partition;
        const esp_partition_t *running = esp_ota_get_running_partition();

        if ((partition->address == running->address) && (partition->size == running->size)) {

            const esp_partition_pos_t part = {
                .offset = running->address,
                .size = running->size,
            };
            esp_image_metadata_t metadata;
            esp_image_get_metadata(&part, &metadata);

            offset = metadata.image_len;
            ESP_LOGD(TAG, "partition:%s(0x%x), offset:0x%X", partition->label, (unsigned int)partition->address, (unsigned int)offset);
            ESP_GOTO_ON_FALSE(partition->size > offset, ESP_ERR_INVALID_SIZE, err, TAG, "Partition %s size is insufficient", partition->label);
        }

        size = partition->size - offset;
    }

    if (map_asset->flags.use_fs) {
        uint8_t header[ASSETS_MMAP_HEADER_SIZE] = {0};
        fseek(map_asset->file_handle, 0, SEEK_SET);
        size_t header_read = fread(header, 1, sizeof(header), map_asset->file_handle);
        ESP_GOTO_ON_FALSE(header_read >= ASSETS_TABLE_OFFSET, ESP_ERR_INVALID_SIZE, err, TAG, "fread header failed");
        mmap_assets_parse_format(header, &format);
        ESP_GOTO_ON_FALSE(mmap_assets_format_is_valid(&format), ESP_ERR_INVALID_SIZE, err, TAG, "invalid mmap assets header");

        if (config->flags.full_check) {
            uint32_t read_offset = format.table_offset;
            uint32_t bytes_left = format.stored_len;
            uint8_t buffer[1024];

            while (bytes_left > 0) {
                uint32_t read_size = (bytes_left > sizeof(buffer)) ? sizeof(buffer) : bytes_left;
                fseek(map_asset->file_handle, read_offset, SEEK_SET);
                size_t bytes_read = fread(buffer, 1, read_size, map_asset->file_handle);
                ESP_GOTO_ON_FALSE(bytes_read == read_size, ESP_ERR_INVALID_SIZE, err, TAG, "fread failed");

                calculated_checksum += compute_checksum(buffer, read_size);
                read_offset += read_size;
                bytes_left -= read_size;
            }
            calculated_checksum &= 0xFFFF;
        }
    } else if (map_asset->flags.mmap_enable) {
        const esp_partition_t *partition = map_asset->partition;
        int free_pages = spi_flash_mmap_get_free_pages(ESP_PARTITION_MMAP_DATA);
        uint32_t storage_size = free_pages * 64 * 1024;
        ESP_LOGD(TAG, "The storage free size is %ld KB", storage_size / 1024);
        ESP_LOGD(TAG, "The partition size is %ld KB", size / 1024);
        ESP_GOTO_ON_FALSE((storage_size > size), ESP_ERR_INVALID_SIZE, err, TAG, "The free size is less than %s partition required", partition->label);

        mmap_handle = (esp_partition_mmap_handle_t *)malloc(sizeof(esp_partition_mmap_handle_t));
        ESP_GOTO_ON_ERROR(esp_partition_mmap(partition, offset, size, ESP_PARTITION_MMAP_DATA, &root, mmap_handle), err, TAG, "esp_partition_mmap failed");

        mmap_assets_parse_format((const uint8_t *)root, &format);
        ESP_GOTO_ON_FALSE(mmap_assets_format_is_valid(&format), ESP_ERR_INVALID_SIZE, err, TAG, "invalid mmap assets header");

        if (config->flags.full_check) {
            calculated_checksum = compute_checksum((const uint8_t *)root + format.table_offset, format.stored_len);
        }
    } else {
        const esp_partition_t *partition = map_asset->partition;
        uint8_t header[ASSETS_MMAP_HEADER_SIZE] = {0};
        ESP_GOTO_ON_ERROR(esp_partition_read(partition, offset, header, sizeof(header)), err, TAG, "esp_partition_read header failed");
        mmap_assets_parse_format(header, &format);
        ESP_GOTO_ON_FALSE(mmap_assets_format_is_valid(&format), ESP_ERR_INVALID_SIZE, err, TAG, "invalid mmap assets header");

        if (config->flags.full_check) {
            uint32_t read_offset = offset + format.table_offset;
            uint32_t bytes_left = format.stored_len;
            uint8_t buffer[1024];

            while (bytes_left > 0) {
                uint32_t read_size = (bytes_left > sizeof(buffer)) ? sizeof(buffer) : bytes_left;
                ESP_GOTO_ON_ERROR(esp_partition_read(partition, read_offset, buffer, read_size), err, TAG, "esp_partition_read failed");

                calculated_checksum += compute_checksum(buffer, read_size);
                read_offset += read_size;
                bytes_left -= read_size;
            }
            calculated_checksum &= 0xFFFF;
        }
    }

    if (config->flags.full_check) {
        ESP_GOTO_ON_FALSE(calculated_checksum == format.stored_chksum, ESP_ERR_INVALID_CRC, err, TAG, "bad full checksum");
    }

    if (config->flags.app_bin_check) {
        if (config->max_files != format.stored_files) {
            ret = ESP_ERR_INVALID_SIZE;
            ESP_LOGE(TAG, "bad input file num: Input %d, Stored %d", config->max_files, format.stored_files);
        }

        if (config->checksum != format.stored_chksum) {
            ret = ESP_ERR_INVALID_CRC;
            ESP_LOGE(TAG, "bad input chksum: Input 0x%x, Stored 0x%x", (unsigned int)config->checksum, (unsigned int)format.stored_chksum);
        }
    }

    map_asset->stored_files = format.stored_files;

    item = (mmap_assets_item_t *)calloc(format.stored_files, sizeof(mmap_assets_item_t));
    ESP_GOTO_ON_FALSE(item, ESP_ERR_NO_MEM, err, TAG, "no mem for asset item");

    if (map_asset->flags.use_fs) {
        mmap_assets_table_t *table = malloc(sizeof(mmap_assets_table_t) * format.stored_files);
        ESP_GOTO_ON_FALSE(table, ESP_ERR_NO_MEM, err, TAG, "no mem for asset table");
        (item + 0)->table = table;
        uint8_t entry[sizeof(mmap_assets_table_t)] = {0};

        for (int i = 0; i < format.stored_files; i++) {
            fseek(map_asset->file_handle, format.table_offset + i * format.entry_size, SEEK_SET);
            size_t bytes_read = fread(entry, 1, format.entry_size, map_asset->file_handle);
            ESP_GOTO_ON_FALSE(bytes_read == format.entry_size, ESP_ERR_INVALID_SIZE, err, TAG, "fread table failed");
            mmap_assets_parse_table_entry(entry, &format, table + i);

            (item + i)->table = (table + i);
            (item + i)->asset_mem = (char *)(format.data_offset + table[i].asset_offset);
        }
    } else if (map_asset->flags.mmap_enable) {
        mmap_assets_table_t *table = malloc(sizeof(mmap_assets_table_t) * format.stored_files);
        ESP_GOTO_ON_FALSE(table, ESP_ERR_NO_MEM, err, TAG, "no mem for asset table");
        (item + 0)->table = table;
        for (int i = 0; i < format.stored_files; i++) {
            mmap_assets_parse_table_entry((const uint8_t *)root + format.table_offset + i * format.entry_size, &format, table + i);
            (item + i)->table = (table + i);
            (item + i)->asset_mem = (const char *)root + format.data_offset + table[i].asset_offset;
        }
    } else {
        const esp_partition_t *partition = map_asset->partition;
        mmap_assets_table_t *table = malloc(sizeof(mmap_assets_table_t) * format.stored_files);
        ESP_GOTO_ON_FALSE(table, ESP_ERR_NO_MEM, err, TAG, "no mem for asset table");
        (item + 0)->table = table;
        uint8_t entry[sizeof(mmap_assets_table_t)] = {0};

        for (int i = 0; i < format.stored_files; i++) {
            ESP_GOTO_ON_ERROR(esp_partition_read(partition, offset + format.table_offset + i * format.entry_size, entry, format.entry_size), err, TAG, "esp_partition_read table failed");
            mmap_assets_parse_table_entry(entry, &format, table + i);
            (item + i)->table = (table + i);
            (item + i)->asset_mem = (char *)(offset + format.data_offset + table[i].asset_offset);
        }
    }

    for (int i = 0; i < format.stored_files; i++) {
        ESP_LOGD(TAG, "[%d], offset:[%" PRIu32 "], size:[%" PRIu32 "], name:%s, %p",
                 i,
                 (item + i)->table->asset_offset,
                 (item + i)->table->asset_size,
                 (item + i)->table->asset_name,
                 (item + i)->asset_mem);

        if (config->flags.metadata_check) {
            uint16_t magic_data, *magic_ptr = NULL;
            if (map_asset->flags.mmap_enable) {
                magic_ptr = (uint16_t *)(item + i)->asset_mem;
            } else if (map_asset->flags.use_fs) {
                fseek(map_asset->file_handle, (int)(item + i)->asset_mem, SEEK_SET);
                fread(&magic_data, ASSETS_FILE_MAGIC_LEN, 1, map_asset->file_handle);
                magic_ptr = &magic_data;
            } else {
                esp_partition_read(map_asset->partition, (int)(item + i)->asset_mem, &magic_data, ASSETS_FILE_MAGIC_LEN);
                magic_ptr = &magic_data;
            }
            ESP_GOTO_ON_FALSE(*magic_ptr == ASSETS_FILE_MAGIC_HEAD, ESP_ERR_INVALID_CRC, err, TAG,
                              "(%s) bad file magic header", (item + i)->table->asset_name);
        }
    }

    map_asset->mmap_handle = mmap_handle;
    map_asset->item = item;
    map_asset->max_asset = format.stored_files;
    *ret_item = (mmap_assets_handle_t)map_asset;

    ESP_LOGD(TAG, "new asset handle:@%p", map_asset);

    ESP_LOGI(TAG, "Partition '%s' successfully created, version: %d.%d.%d",
             config->partition_label, ESP_MMAP_ASSETS_VER_MAJOR, ESP_MMAP_ASSETS_VER_MINOR, ESP_MMAP_ASSETS_VER_PATCH);

    return ret;

err:
    if (item) {
        if ((item + 0)->table) {
            free((void *)(item + 0)->table);
        }
        free(item);
    }

    if (mmap_handle) {
        esp_partition_munmap(*mmap_handle);
        free(mmap_handle);
    }

    if (map_asset) {
        if (map_asset->file_handle) {
            fclose(map_asset->file_handle);
        }
        if (map_asset->mutex) {
            vSemaphoreDelete(map_asset->mutex);
        }
        free(map_asset);
    }

    return ret;
}

esp_err_t mmap_assets_del(mmap_assets_handle_t handle)
{
    ESP_RETURN_ON_FALSE(handle, ESP_ERR_INVALID_ARG, TAG, "handle is invalid");
    mmap_assets_t *map_asset = (mmap_assets_t *)(handle);

    if (map_asset->mmap_handle) {
        esp_partition_munmap(*(map_asset->mmap_handle));
        free(map_asset->mmap_handle);
    }

    if (map_asset->file_handle) {
        fclose(map_asset->file_handle);
    }

    if (map_asset->mutex) {
        vSemaphoreDelete(map_asset->mutex);
    }

    if (map_asset->item) {
        if ((map_asset->item + 0)->table) {
            free((void *)(map_asset->item + 0)->table);
        }
        free(map_asset->item);
    }

    if (map_asset) {
        free(map_asset);
    }

    return ESP_OK;
}

int mmap_assets_get_stored_files(mmap_assets_handle_t handle)
{
    ESP_RETURN_ON_FALSE(handle, -1, TAG, "handle is invalid");
    mmap_assets_t *map_asset = (mmap_assets_t *)(handle);

    return map_asset->stored_files;
}

size_t mmap_assets_copy_mem(mmap_assets_handle_t handle, size_t offset, void *dest_buffer, size_t size)
{
    esp_err_t ret = ESP_OK;
    size_t bytes_copied = 0;

    ESP_RETURN_ON_FALSE(handle, 0, TAG, "handle is invalid");
    ESP_RETURN_ON_FALSE(dest_buffer, 0, TAG, "dest_buffer is invalid");
    ESP_RETURN_ON_FALSE(offset, 0, TAG, "Invalid offset: %zu", offset);

    mmap_assets_t *map_asset = (mmap_assets_t *)(handle);

    ESP_GOTO_ON_FALSE(xSemaphoreTake(map_asset->mutex, portMAX_DELAY) == pdTRUE,
                      ESP_ERR_TIMEOUT, err, TAG, "Failed to acquire file mutex");

    if (map_asset->flags.mmap_enable) {
        memcpy(dest_buffer, (void *)offset, size);
        bytes_copied = size;
    } else if (map_asset->flags.use_fs) {
        fseek(map_asset->file_handle, offset, SEEK_SET);
        bytes_copied = fread(dest_buffer, 1, size, map_asset->file_handle);

    } else {
        ret = esp_partition_read(map_asset->partition, offset, dest_buffer, size);
        ESP_GOTO_ON_ERROR(ret, err, TAG, "esp_partition_read failed");
        bytes_copied = size;
    }

    xSemaphoreGive(map_asset->mutex);
    return bytes_copied;

err:
    if (map_asset->mutex) {
        xSemaphoreGive(map_asset->mutex);
    }
    return 0;
}

size_t mmap_assets_copy_by_index(mmap_assets_handle_t handle, int index, void *dest_buffer, size_t size)
{
    ESP_RETURN_ON_FALSE(handle, 0, TAG, "handle is invalid");
    ESP_RETURN_ON_FALSE(dest_buffer, 0, TAG, "dest_buffer is invalid");

    mmap_assets_t *map_asset = (mmap_assets_t *)(handle);
    ESP_RETURN_ON_FALSE(map_asset->max_asset > index, 0, TAG,
                        "Invalid index: %d. Maximum index is %d.", index, map_asset->max_asset);

    uint32_t asset_size = (map_asset->item + index)->table->asset_size - ASSETS_FILE_MAGIC_LEN;
    if (size > asset_size) {
        size = asset_size;
    }

    const char *asset_mem = (map_asset->item + index)->asset_mem;

    if (map_asset->flags.mmap_enable) {
        memcpy(dest_buffer, asset_mem + ASSETS_FILE_MAGIC_LEN, size);
        return size;
    } else {
        size_t mem_offset = (size_t)asset_mem + ASSETS_FILE_MAGIC_LEN;
        return mmap_assets_copy_mem(handle, mem_offset, dest_buffer, size);
    }
}

const uint8_t *mmap_assets_get_mem(mmap_assets_handle_t handle, int index)
{
    ESP_RETURN_ON_FALSE(handle, NULL, TAG, "handle is invalid");

    mmap_assets_t *map_asset = (mmap_assets_t *)(handle);
    ESP_RETURN_ON_FALSE(map_asset->max_asset > index, NULL, TAG,
                        "Invalid index: %d. Maximum index is %d.", index, map_asset->max_asset);

    return (const uint8_t *)((map_asset->item + index)->asset_mem + ASSETS_FILE_MAGIC_LEN);
}

const char *mmap_assets_get_name(mmap_assets_handle_t handle, int index)
{
    ESP_RETURN_ON_FALSE(handle, NULL, TAG, "handle is invalid");

    mmap_assets_t *map_asset = (mmap_assets_t *)(handle);
    ESP_RETURN_ON_FALSE(map_asset->max_asset > index, NULL, TAG,
                        "Invalid index: %d. Maximum index is %d.", index, map_asset->max_asset);

    return (map_asset->item + index)->table->asset_name;
}

int mmap_assets_get_size(mmap_assets_handle_t handle, int index)
{
    ESP_RETURN_ON_FALSE(handle, -1, TAG, "handle is invalid");

    mmap_assets_t *map_asset = (mmap_assets_t *)(handle);
    ESP_RETURN_ON_FALSE(map_asset->max_asset > index, -1, TAG,
                        "Invalid index: %d. Maximum index is %d.", index, map_asset->max_asset);

    return (map_asset->item + index)->table->asset_size;
}

int mmap_assets_get_width(mmap_assets_handle_t handle, int index)
{
    ESP_RETURN_ON_FALSE(handle, -1, TAG, "handle is invalid");

    mmap_assets_t *map_asset = (mmap_assets_t *)(handle);
    ESP_RETURN_ON_FALSE(map_asset->max_asset > index, -1, TAG,
                        "Invalid index: %d. Maximum index is %d.", index, map_asset->max_asset);

    return (map_asset->item + index)->table->asset_width;
}

int mmap_assets_get_height(mmap_assets_handle_t handle, int index)
{
    ESP_RETURN_ON_FALSE(handle, -1, TAG, "handle is invalid");

    mmap_assets_t *map_asset = (mmap_assets_t *)(handle);
    ESP_RETURN_ON_FALSE(map_asset->max_asset > index, -1, TAG,
                        "Invalid index: %d. Maximum index is %d.", index, map_asset->max_asset);

    return (map_asset->item + index)->table->asset_height;
}
