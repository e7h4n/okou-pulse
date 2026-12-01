#include "auth.hpp"
#include "storage.hpp"
#include <mbedtls/base64.h>
#include <cassert>

using namespace okou;
static Json record;
Json storage::read_json(const std::string &) { return record; }
void storage::write_json_atomic(const std::string &, const Json &value) { record = value; }
Http::Http(std::atomic_bool *cancelled) : cancelled_(cancelled) {}

static Tokens fixture(const Config &config, bool with_workspace) {
    Json claims = {{"client_id",config.oauth_client_id},{"sub","user_fixture"},{"exp",2000000000}};
    if (with_workspace) claims["org_id"] = "org_fixture";
    const auto raw = claims.dump();
    std::string encoded(4*((raw.size()+2)/3)+1, '\0');
    size_t length = 0;
    assert(mbedtls_base64_encode(reinterpret_cast<unsigned char *>(encoded.data()), encoded.size(),
        &length, reinterpret_cast<const unsigned char *>(raw.data()), raw.size()) == 0);
    encoded.resize(length);
    while (encoded.back() == '=') encoded.pop_back();
    Tokens tokens;
    tokens.access_token = "fixture." + encoded + ".fixture";
    tokens.refresh_token = "fixture";
    tokens.expires_at = 2000000000;
    return tokens;
}

int main() {
    Config current;
    Config old = current;
    old.oauth_scope = "openid profile offline_access okou:subscription:read";
    assert(current.oauth_scope == old.oauth_scope + " user:org:read");
    Http http;
    OAuth oauth(current, http);
    OAuth(old, http).save(fixture(old, true));
    assert(!oauth.load().valid()); // Even a well-formed JWT cannot override its older grant.
    oauth.save(fixture(current, false));
    assert(!oauth.load().valid()); // Current binding, missing workspace.
    oauth.save(fixture(current, true));
    assert(oauth.load().valid());
}
