#include "keyfile.h"
#include "console.h"
#include "memory.h"
#include "storage.h"
#include "string.h"

sshkey_result_t keyfile_load(const char *path, const char *password, ssh_key_t **key, char *error,
                             size_t error_size)
{
    char *text;
    size_t size;
    *key = NULL;
    const int err = fs_read(path, &text, &size);
    if (err != FS_OK) {
        ksnprintf(error, error_size, "%s: %s", fs_base_name(path), fs_error_text(err));
        return SSHKEY_BAD;
    }
    const sshkey_result_t result = sshkey_read(text, size, password, key, error, error_size);
    memset(text, 0, size);
    kfree(text);
    return result;
}

/* Sucht Namen, von denen es noch keinen gibt. */
static int free_paths(const char *folder, char path[FS_PATH_MAX], char public_path[FS_PATH_MAX])
{
    char name[40];
    for (int i = 1; i < 1000; i++) {
        ksnprintf(name, sizeof(name), i > 1 ? "id_ed25519-%d" : "id_ed25519", i);
        if (!fs_join(folder, name, path))
            return FS_ERR_LONG;
        strlcpy(name + strlen(name), ".pub", 5);
        if (!fs_join(folder, name, public_path))
            return FS_ERR_LONG;
        if (!fs_find(path) && !fs_is_folder(path) && !fs_find(public_path) &&
            !fs_is_folder(public_path))
            return FS_OK;
    }
    return FS_ERR_EXISTS;
}

static int save(const char *path, const char *text)
{
    const int err = fs_write(path, text, strlen(text), false);
    const file_t *f = fs_find(path);
    return err == FS_OK && storage_available() && f && !f->saved ? FS_ERR_STORAGE : err;
}

bool keyfile_create(const char *folder, const char *password, char path[FS_PATH_MAX], char *error,
                    size_t error_size)
{
    char secret[SSHKEY_TEXT_MAX], public[SSHKEY_TEXT_MAX], public_path[FS_PATH_MAX];
    int err = free_paths(folder, path, public_path);
    if (err == FS_OK && !sshkey_create(password, "helloos", secret, public))
        err = FS_ERR_MEMORY;
    if (err == FS_OK) {
        err = save(path, secret);
        if (err == FS_OK)
            err = save(public_path, public);
        if (err != FS_OK) {             /* ein halbes Paar nützt niemandem */
            fs_remove(path);
            fs_remove(public_path);
        }
        memset(secret, 0, sizeof(secret));
    }
    if (err != FS_OK)
        strlcpy(error, fs_error_text(err), error_size);
    return err == FS_OK;
}
