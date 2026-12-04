// SPDX-License-Identifier: MIT
#pragma once

#include "http_client.hpp"
#include "okou_types.hpp"

namespace okou {

class OAuth {
  public:
    OAuth(Config config, Http &http);

    void set_config(Config config);
    bool discover(Error &err);
    bool begin(DeviceCode &out, Error &err);
    bool poll(const DeviceCode &code, PollResult &out, Error &err);
    bool refresh(const Tokens &previous, Tokens &out, Error &err);
    Tokens load() const;
    void save(const Tokens &tokens) const;
    void logout(const Tokens &tokens);

  private:
    bool parse_tokens(const Json &body, Tokens &out, Error &err, const Tokens &previous = {}) const;

    Config config_;
    Http &http_;
    Json metadata_;
};

} // namespace okou
