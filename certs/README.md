# certs/

In diesem Ordner liegen **keine** echten Zertifikate — im Docker-Betrieb
wird die Testbed-PKI read-only nach `/certs` gemountet
(`../DO_NOT_COMMIT/CA`, siehe docker-compose.yml):

```
/certs/root/certs/ca.crt.pem            Root-CA (Server-Validierung)
/certs/clients/service-laptop-01.crt    Client-Identitaet dieses Tools
/certs/clients/service-laptop-01.key    privater Schluessel (0600, nie in Git)
```

Weitere Client-Identitaeten stellt das CA-Skript aus:
`DO_NOT_COMMIT/CA/issue_device_cert.sh <identity> <out> v3_client <basename>`

Fuer eine native Installation gilt das Layout aus dem Konzept (§17):

```
/etc/fountainer/certs/root_ca.crt
/etc/fountainer/certs/client.crt
/etc/fountainer/private/client.key      (Owner fountainer, Mode 0600)
```

Regeln (Konzept §14/§16): Keys niemals in Git, Logs oder der Binary;
die Konfiguration enthaelt nur Dateipfade. Zertifikatsrotation erfolgt
durch Dateitausch + Neustart, ohne Neukompilierung.
