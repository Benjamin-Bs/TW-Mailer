# TW-Mailer Pro

Ein einfacher C++-Mail-Client und -Server mit TCP-Sockets und einem dateibasierten Mail-Spool.

## Voraussetzungen

Der Quellcode verwendet POSIX-Sockets und daher muss das Programm unter Linux ausgeführt werden. Unter Windows wird WSL empfohlen.

In WSL sind Make und der C++-Compiler erforderlich:

```bash
sudo apt update
sudo apt install build-essential libldap2-dev
```

Prüfen:

```bash
make --version
g++ --version
```

## Projektstruktur

- `twmailer-server.cpp` - TCP-Mailserver
- `twmailer-client.cpp` - interaktiver Mailclient
- `Makefile` - baut beide Programme
- `mail-spool/` - Standardverzeichnis für gespeicherte Nachrichten

## Projekt in WSL öffnen

Das Windows-Projekt kann direkt über `/mnt/c` geöffnet werden:

```bash
cd /mnt/c/Users/bsulj/OneDrive/Desktop/FH/TW-Mailer
```

Falls sich das Projekt an einem anderen Ort befindet, ersetze den Pfad entsprechend.

## Mit Make kompilieren

Alle ausführbaren Programme bauen:

```bash
make
```

Nur den Server bauen:

```bash
make twmailer-server
```

Nur den Client bauen:

```bash
make twmailer-client
```

Alle Binärdateien und Objektdateien entfernen:

```bash
make clean
```

Die C++-Flags `-std=c++17 -Wall -Wextra` sind bereits im Makefile gesetzt.

## Server starten

Syntax:

```bash
./twmailer-server <port> <mail-spool-verzeichnis>
```

Beispiel:

```bash
./twmailer-server 5000 mail-spool
```

Der Server läuft danach auf Port `5000`. Das Terminal muss geöffnet bleiben. Mit `Strg+C` wird der Server beendet.

Der Port darf nicht bereits von einem anderen Programm verwendet werden. Für lokale Tests kann jeder freie Port ab `1024` verwendet werden.

## Client starten

Das Projekt muss so gestartet werden, dass ein zweites Terminal gleichzeitig den Server erreichen kann.

In einem neuen WSL-Terminal:

```bash
cd /mnt/c/Users/bsulj/OneDrive/Desktop/FH/TW-Mailer
./twmailer-client 127.0.0.1 5000
```

Für eine Verbindung zu einer anderen Maschine ersetze `127.0.0.1` durch deren IPv4-Adresse.

## Programm verwenden

Beim Start meldest du dich mit deinem LDAP-Benutzernamen und Passwort an. Der Server bindet sich direkt mit dem Login-Namen und Passwort an `ldap.technikum-wien.at:389`; er führt keine anonyme LDAP-Suche aus. Nach drei fehlgeschlagenen Anmeldungen wird die IP-Adresse fuer 60 Sekunden gesperrt; Sperren und Fehlversuche werden im Mail-Spool gespeichert.

Nach erfolgreichem Login verwendet der Server den angemeldeten Benutzernamen fuer alle Befehle. Benutzername und Nachrichtensender werden daher nicht mehr in `LIST`, `READ`, `DEL` oder `SEND` vom Client uebertragen.

Die Anmeldung verwendet gemaess Aufgabenprotokoll Klartext-Passwoerter ueber TCP. Verwende den Client deshalb nur in einem vertrauenswuerdigen Netzwerk.

Die Befehle und ihre Nutzdaten werden zeilenweise uebertragen:

```text
LOGIN\n<LDAP username>\n<password>\n
SEND\n<receiver>\n<subject>\n<body lines>\n.\n
LIST\n
READ\n<message number>\n
DEL\n<message number>\n
QUIT\n
```

`LOGIN` antwortet mit `OK\n` oder `ERR\n`. `SEND`, `READ` und `DEL` antworten ebenfalls mit `OK\n` oder `ERR\n`; `LIST` liefert zuerst die Anzahl der Nachrichten und danach je eine Betreffzeile. `READ` liefert nach `OK\n` den gespeicherten Absender, Betreff und Nachrichtentext und beendet die Antwort mit einer eigenen Punktzeile. `QUIT` ist auch ohne Anmeldung erlaubt.

Verfügbare Befehle:

- `SEND` - neue Nachricht an einen gültigen Empfänger senden
- `LIST` - Betreffs aller Nachrichten im eigenen Postfach anzeigen
- `READ` - eine Nachricht anhand ihrer Nummer lesen
- `DEL` - eine Nachricht anhand ihrer Nummer löschen
- `QUIT` - Verbindung zum Server beenden

Beim Senden muss der Text mit einer eigenen Zeile beendet werden, die nur einen Punkt enthält:

```text
Betreff eingeben
Hallo,
dies ist eine Nachricht.
.
```

## Beispielablauf

Terminal 1:

```bash
cd /mnt/c/Users/bsulj/OneDrive/Desktop/FH/TW-Mailer
make
./twmailer-server 5000 mail-spool
```

Terminal 2:

```bash
cd /mnt/c/Users/bsulj/OneDrive/Desktop/FH/TW-Mailer
./twmailer-client 127.0.0.1 5000
```

Danach als ersten Benutzer beispielsweise `bsuljevic` eingeben. Um eine Nachricht an `jschwarz` zu senden, wird bei `SEND` der Empfänger `jschwarz` verwendet.

## Ablage von Nachrichten

Nachrichten werden so abgelegt:

```text
mail-spool/
└── <benutzername>/
    ├── 1.txt
    ├── 2.txt
    └── ...
```

Eine Datei enthält Zeile für Zeile:

```text
absender
betreff
nachrichtentext
```

Beim Löschen werden nachfolgende Dateien umbenannt, damit die Nummerierung keine Lücken enthält.

Der Server startet fuer jede Verbindung einen eigenen Prozess. `.twmailer-mail.lock` schuetzt die Zuweisung von Nachrichtennummern, das Lesen und die Umnummerierung beim Loeschen vor konkurrierenden Aenderungen. `.twmailer-auth.lock` schuetzt das gemeinsame Lesen und Schreiben der Anmeldeversuche und IP-Sperren in `.twmailer-auth-state`. Die Sperre wird mit `flock` pro kritischem Dateizugriff gesetzt.

TCP ist ein Bytestrom und erhaelt keine Nachrichtengrenzen. Client und Server lesen deshalb zeilenweise bis `\n`; `sendAll` wiederholt Teil-Sendungen, bis die Antwort vollstaendig uebertragen wurde. Es gibt keine feste Groessenbegrenzung fuer den Nachrichtentext: Er wird dynamisch gepuffert und belegt waehrend SEND Speicher proportional zur Nachrichtengroesse.

Die Pro-Implementierung verwendet C++17, POSIX-TCP-Sockets, `fork()`/`flock()`, `std::filesystem` und die OpenLDAP-C-API (`libldap`, `liblber`). Die benoetigten Protokollaenderungen sind: LOGIN vor allen anderen Befehlen, Benutzer und Absender aus der authentifizierten Sitzung, keine Username-Felder bei LIST/READ/DEL sowie nur der Empfaenger bei SEND.

## Häufige Probleme

### `make` wird nicht gefunden

In WSL zuerst die Build-Werkzeuge installieren:

```bash
sudo apt install build-essential libldap2-dev
```

### `Bind auf Port ... fehlgeschlagen`

Ein anderer Prozess verwendet diesen Port bereits. Server mit einem freien Port starten, zum Beispiel:

```bash
./twmailer-server 5001 mail-spool
```

Danach den Client mit demselben Port starten:

```bash
./twmailer-client 127.0.0.1 5001
```

### `Verbindung zum Server fehlgeschlagen`

Prüfen:

- Läuft der Server noch?
- Verwenden Client und Server denselben Port?
- Wird `127.0.0.1` verwendet, wenn beide Programme in derselben WSL-Umgebung laufen?

### WSL- oder Linux-Befehle funktionieren in PowerShell nicht

Entweder im WSL-Terminal ausführen oder eine WSL-Sitzung mit folgendem Befehl öffnen:

```powershell
wsl
```

Direkt unter Windows PowerShell oder CMD kann dieses Projekt nicht normal gebaut werden, da die Quellen POSIX-APIs wie `<unistd.h>` und `<sys/socket.h>` verwenden.

## Neu kompilieren

Nach Änderungen am Quellcode:

```bash
make clean
make
```
