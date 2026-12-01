// SPDX-License-Identifier: MIT
#pragma once

#include "okou_types.hpp"
#include <atomic>
#include <cstddef>
#include <map>
#include <string>
#include <string_view>

namespace okou {

class Http {
  public:
    explicit Http(std::atomic_bool *cancelled = nullptr);
    HttpResponse request(const std::string &method, const std::string &url,
                         std::string_view body = {}, const std::string &bearer = {},
                         const std::map<std::string, std::string> &headers = {},
                         std::size_t body_limit = 512 * 1024);
    static std::string encode(const std::string &value);

  private:
    std::atomic_bool *cancelled_ = nullptr;
};

} // namespace okou
