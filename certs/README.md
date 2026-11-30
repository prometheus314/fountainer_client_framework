# certs/

In diesem Ordner liegen **keine** Zertifikate oder Schlüssel (`.gitignore`
schließt alles außer dieser Datei aus). Im Docker-Betrieb wird die PKI
read-only nach `/certs` gemountet (Quellpfad siehe `docker-compose.yml`),
die HMAC-Schlüssel der Geräte nach `/secrets`:

```
/certs/root/certs/ca.crt.pem            Root-CA (Prüfung des Gerätezertifikats)
/certs/clients/<identitaet>.crt         Client-Zertifikat dieses Werkzeugs
/certs/clients/<identitaet>.key         privater Schlüssel (Mode 0600)
/secrets/<geraet>.hmac                  HMAC-Schlüssel, 64 Hex-Zeichen (Mode 0600)
```

Für eine native Installation bietet sich an:

```
/etc/fountainer/certs/root_ca.crt
/etc/fountainer/certs/client.crt
/etc/fountainer/private/client.key      (Owner fountainer, Mode 0600)
```

Regeln: Schlüssel niemals in Git, Logs oder das Binary; die Konfiguration
enthält nur Dateipfade. Zertifikatsrotation erfolgt durch Dateitausch und
Neustart, ohne Neukompilierung. Verschlüsselte private Schlüssel werden
nicht unterstützt (keine interaktive Passphrase-Abfrage).
