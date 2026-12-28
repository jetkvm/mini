# JetKVM cloud OIDC validator

This component validates the OIDC ID token in the upstream JetKVM cloud protocol. Each call takes the cloud's OIDC issuer; an empty issuer, or `https://accounts.google.com`, means Google. `jetkvm_oidc_validate_registration()` requires the cloud's client ID in `aud` and returns `<client ID>:<sub>`. `jetkvm_oidc_validate_session()` accepts a token when `<a>:<sub>` equals the saved identity for one of its audiences `a`; the identity is compared whole, so a client ID can contain a colon.

It accepts only `RS256` tokens, and checks `exp` and `iat` against a trusted wall clock with 60 seconds of skew. An optional `nbf` gets five minutes, as in go-oidc v3.16. All inputs are size-limited and lexically checked before cJSON parses them. Tokens and identities are never logged.

- Google: the token's `iss` is `https://accounts.google.com` or `accounts.google.com`. The keys come from Google's JSON Web Key Set (JWKS) URL, or from the mock cloud in `JETKVM_MOCK_CLOUD_JWKS_URL` bench builds. There is no discovery request.
- Another issuer: as go-oidc, the validator gets `<issuer without one trailing slash>/.well-known/openid-configuration` (at most 16 KiB). The document's `issuer` must equal the issuer exactly, and its `jwks_uri` (`http` or `https`, with a host) holds the keys. The validator keeps that URL until a key set fetch fails or the issuer changes. The token's `iss` must equal the issuer exactly. An `http://` issuer works. An `https://` issuer must have a certificate from the ESP-IDF certificate bundle, so a provider with a private CA certificate does not work.

The key set is at most 32 KiB with 8 usable RSA keys of at most 4096 bits; the key sets of Google, Microsoft Entra ID (one tenant), Keycloak, Authentik and Dex fit. Keys are cached for one issuer at a time, per `Cache-Control: max-age`, with refresh at most every 30 seconds. A change of issuer drops the cached keys. For an issuer other than Google the keys last at least one refresh interval, because Keycloak serves them with `no-cache`.

`jetkvm_oidc_core.c` is platform-neutral, `jetkvm_oidc_mbedtls.c` verifies signatures, and `jetkvm_oidc_esp.c` adapts HTTPS, clock and locking. Depends on `espressif/cjson` `^1.7.19`. Tests: `tests/run_host_tests.sh`.
