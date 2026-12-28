# JetKVM cloud registration

This component runs the JetKVM cloud registration transaction for `device_api`. It ignores the request's `cloudApi`, posts `{"tempToken": ...}` to `{CloudURL}/devices/token` over verified HTTPS, and requires a non-empty `secretToken` and `googleClientId` in the answer. `googleClientId` is the cloud's client ID at its OIDC provider. An optional `oidcIssuer` names that provider; it must be an `http` or `https` URL with a host. A missing or empty `oidcIssuer`, or `https://accounts.google.com`, means Google and is saved as an empty issuer. Only then does the injected OIDC validator check the login against that issuer, with the client ID in `aud`, and derive the `<client ID>:<sub>` identity. The save callback runs once, after every check passes, and saves the issuer with the token and the identity.

- `jetkvm_cloud_registration_register_snapshot()` is the entry point for a device-state owner. Its save callback must compare and swap on the state generation and `CloudURL`, so a concurrent URL change is not overwritten or given credentials from the old API.
- `jetkvm_cloud_registration_run_transaction()` also takes an injected exchange, for tests.
- `jetkvm_cloud_registration_register()` reads and writes NVS directly and must be serialized against all other cloud configuration writes.

`jetkvm_cloud_adoption.h` holds the one-time code of the adopt button. `jetkvm_cloud_adoption_start()` makes a code of 32 bytes from the hardware random source, as 64 hex digits, and keeps it in RAM for 10 minutes; a new start replaces the code before it. The RPC `startCloudAdoption` (web UI only) returns it, and the adopt button sends it through the cloud sign-in as `state` in the return address. `device_api` passes the request's `state` to `jetkvm_cloud_adoption_consume()` before it contacts the cloud: the call compares in constant time and uses the code up when it matches. Without a matching code, `POST /cloud/register` answers 403.

Tests: `tests/run_host_tests.sh`.
