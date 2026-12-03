// SPDX-License-Identifier: MIT
#include "storage.hpp"
#include "esp_littlefs.h"
#include "esp_log.h"
#include <cerrno>
#include <cstdio>
#include <fcntl.h>
#include <mutex>
#include <stdexcept>
#include <sys/stat.h>
#include <unistd.h>

namespace okou::storage {
namespace {

constexpr char TAG[] = "okou_storage";
std::mutex g_mutex;
bool g_mounted = false;

} // namespace

bool mount_data_partition() {
    std::lock_guard<std::mutex> lock(g_mutex);
    if (g_mounted)
        return true;
    esp_vfs_littlefs_conf_t conf = {};
    conf.base_path = "/data";
    conf.partition_label = "data";
    conf.partition = nullptr;
    conf.format_if_mount_failed = true;
    conf.read_only = false;
    conf.dont_mount = false;
    conf.grow_on_mount = true;
    const esp_err_t err = esp_vfs_littlefs_register(&conf);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to mount /data LittleFS: %s", esp_err_to_name(err));
        return false;
    }
    size_t total = 0, used = 0;
    if (esp_littlefs_info("data", &total, &used) == ESP_OK) {
        ESP_LOGI(TAG, "Mounted /data LittleFS (%u / %u bytes)",
                 static_cast<unsigned>(used), static_cast<unsigned>(total));
    }
    g_mounted = true;
    return true;
}

bool exists(const std::string &path) {
    struct stat st {};
    return ::stat(path.c_str(), &st) == 0 && S_ISREG(st.st_mode);
}

Json read_json(const std::string &path) {
    std::lock_guard<std::mutex> lock(g_mutex);
    int fd = ::open(path.c_str(), O_RDONLY);
    if (fd < 0)
        return Json::object();
    std::string raw;
    char buf[512];
    ssize_t n = 0;
    while ((n = ::read(fd, buf, sizeof(buf))) > 0) {
        if (raw.size() + static_cast<std::size_t>(n) > 65536U) {
            ::close(fd);
            return Json::object();
        }
        raw.append(buf, static_cast<std::size_t>(n));
    }
    ::close(fd);
    if (n < 0 || raw.empty())
        return Json::object();
    try {
        auto j = Json::parse(raw);
        return j.is_object() ? j : Json::object();
    } catch (...) {
        return Json::object();
    }
}

void write_json_atomic(const std::string &path, const Json &value) {
    std::lock_guard<std::mutex> lock(g_mutex);
    const std::string tmp = path + ".tmp";
    const std::string data = value.dump();
    int fd = ::open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd < 0)
        throw std::runtime_error("Cannot open temporary file");
    std::size_t pos = 0;
    while (pos < data.size()) {
        const ssize_t n = ::write(fd, data.data() + pos, data.size() - pos);
        if (n <= 0) {
            ::close(fd);
            ::unlink(tmp.c_str());
            throw std::runtime_error("Write failed");
        }
        pos += static_cast<std::size_t>(n);
    }
    ::fsync(fd);
    ::close(fd);
    if (::rename(tmp.c_str(), path.c_str()) != 0) {
        ::unlink(tmp.c_str());
        throw std::runtime_error("Atomic rename failed");
    }
}

void remove_file(const std::string &path) {
    std::lock_guard<std::mutex> lock(g_mutex);
    ::unlink(path.c_str());
}

void load_config_overrides(Config &cfg) {
    auto j = read_json(cfg.data_dir + "/config.json");
    const bool migrated = j.value("desk_display_config", false);
    if (migrated && j.contains("oauth_client_id") && j["oauth_client_id"].is_string())
        cfg.oauth_client_id = j["oauth_client_id"].get<std::string>();
    if (j.contains("flip_180") && j["flip_180"].is_boolean())
        cfg.flip_180 = j["flip_180"].get<bool>();
    if (j.contains("dual_ring") && j["dual_ring"].is_boolean())
        cfg.dual_ring = j["dual_ring"].get<bool>();
    if (j.contains("esphub_stats_url") && j["esphub_stats_url"].is_string())
        cfg.esphub_stats_url = j["esphub_stats_url"].get<std::string>();
    if (j.contains("esphub_cf_client_id") && j["esphub_cf_client_id"].is_string())
        cfg.esphub_cf_client_id = j["esphub_cf_client_id"].get<std::string>();
    if (j.contains("esphub_cf_client_secret") && j["esphub_cf_client_secret"].is_string())
        cfg.esphub_cf_client_secret = j["esphub_cf_client_secret"].get<std::string>();
    if (!migrated) {
        ESP_LOGI(TAG, "Migrate device auth: saved client override=%d, local session=%d",
                 int(j.contains("oauth_client_id")), int(exists(cfg.data_dir + "/tokens.json")));
        remove_file(cfg.data_dir + "/tokens.json");
        remove_file(cfg.data_dir + "/tokens.json.tmp");
        save_config_overrides(cfg);
    }
}

void save_config_overrides(const Config &cfg) {
    try {
        write_json_atomic(cfg.data_dir + "/config.json",
                          {{"desk_display_config", true},
                           {"oauth_client_id", cfg.oauth_client_id},
                           {"oauth_scope", cfg.oauth_scope},
                           {"flip_180", cfg.flip_180},
                           {"dual_ring", cfg.dual_ring},
                           {"esphub_stats_url", cfg.esphub_stats_url},
                           {"esphub_cf_client_id", cfg.esphub_cf_client_id},
                           {"esphub_cf_client_secret", cfg.esphub_cf_client_secret}});
    } catch (const std::exception &e) {
        ESP_LOGW(TAG, "Save config failed: %s", e.what());
    }
}

} // namespace okou::storage
