// SPDX-License-Identifier: MIT
#pragma once

#include "okou_types.hpp"
#include <string>

namespace okou::storage {

bool mount_data_partition();
bool exists(const std::string &path);
Json read_json(const std::string &path);
void write_json_atomic(const std::string &path, const Json &value);
void remove_file(const std::string &path);

void load_config_overrides(Config &cfg);
void save_config_overrides(const Config &cfg);

} // namespace okou::storage
