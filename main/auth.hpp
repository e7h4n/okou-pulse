// SPDX-License-Identifier: MIT
#pragma once

#include "http_client.hpp"
#include "okou_types.hpp"

namespace okou {

class OAuth {
  public:
    OAuth(Config config, Http &http);

    void set_config(Config config);
    void discover();
    DeviceCode begin();
    PollResult poll(const DeviceCode &code);
    Tokens refresh(const Tokens &previous);
    Tokens load() const;
    void save(const Tokens &tokens) const;
    void logout(const Tokens &tokens);

  private:
    Tokens parse_tokens(const Json &body, const Tokens &previous = {}) const;

    Config config_;
    Http &http_;
    Json metadata_;
};

} // namespace okou
