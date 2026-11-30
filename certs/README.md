# certs/

This folder contains **no** certificates or keys (`.gitignore` excludes
everything except this file). When running in Docker, the PKI is mounted
read-only at `/certs` (source path: see `docker-compose.yml`) and the
devices' HMAC keys at `/secrets`:

```
/certs/root/certs/ca.crt.pem            root CA (verifies the device certificate)
/certs/clients/<identity>.crt           client certificate of this tool
/certs/clients/<identity>.key           private key (mode 0600)
/secrets/<device>.hmac                  HMAC key, 64 hex characters (mode 0600)
```

For a native installation, a suitable layout is:

```
/etc/fountainer/certs/root_ca.crt
/etc/fountainer/certs/client.crt
/etc/fountainer/private/client.key      (owner fountainer, mode 0600)
```

Rules: keys never go into Git, logs or the binary; the configuration
contains file paths only. Certificates are rotated by replacing the files
and restarting, without recompiling. Encrypted private keys are not
supported (no interactive passphrase prompt).
