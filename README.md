# PowerLog

PowerLog leest P1-telegrammen en schrijft CSV-bestanden. Optioneel publiceert
het programma een momentopname via libmosquitto. Deze MQTT-uitvoer is bedoeld
voor monitoring; er is geen Cerbo-, D-Bus- of ESS-integratie in dit project.

## Bouwen en testen

Benodigd: CMake, een C++20-compiler, Curses, pkg-config en libmosquitto-dev.

```sh
cmake -S . -B build -DPOWERLOG_WITH_MQTT=ON
cmake --build build -j"$(nproc)"
ctest --test-dir build --output-on-failure
```

De MQTT-integratietests gebruiken een afzonderlijke tijdelijke broker op
localhost en worden alleen toegevoegd als `mosquitto` en `mosquitto_passwd`
aanwezig zijn. Ze gebruiken uitsluitend een tijdelijk testwachtwoord. Voor een
build zonder MQTT en zonder libmosquitto:

```sh
cmake -S . -B build -DPOWERLOG_WITH_MQTT=OFF
cmake --build build -j"$(nproc)"
```

Schakel met `-DPOWERLOG_WITH_MQTT=ON` weer terug.

## MQTT configureren

De broker en het MQTT-account moeten al bestaan. MQTT is standaard uit. Als
`/etc/powerlog/mqtt.conf` ontbreekt, blijft PowerLog zonder MQTT werken. Maak
bij een nieuwe installatie een configuratie uit [mqtt.conf.example](mqtt.conf.example),
zet `mqtt.enabled=true` en wijzig de instellingen voor uw broker:

```sh
sudo -A install -d -m 755 /etc/powerlog
sudo -A install -m 644 mqtt.conf.example /etc/powerlog/mqtt.conf
sudo -A editor /etc/powerlog/mqtt.conf
```

Kopieer dit voorbeeld niet over een bestaande configuratie. Het wachtwoord
hoort **niet** in de configuratie of in Git. Maak voor een nieuwe installatie
een bestand, eigendom van de gebruiker die PowerLog uitvoert. Het volgende
voorbeeld gebruikt de huidige gebruiker; pas eigenaar en groep aan als een
systemd-service onder een andere gebruiker draait:

```sh
sudo -A install -o "$(id -un)" -g "$(id -gn)" -m 600 /dev/null /etc/powerlog/mqtt-password
editor /etc/powerlog/mqtt-password
```

Doe dit niet als het wachtwoordbestand al bestaat: het `install`-commando
vervangt de inhoud. Zet het wachtwoord op de eerste regel. Andere gebruikers
mogen het bestand niet kunnen lezen; PowerLog waarschuwt bij groeps- of
wereldrechten. Het wachtwoord wordt niet gelogd.

Voor een afwijkend configuratiepad kan de omgevingsvariabele
`POWERLOG_MQTT_CONFIG` worden ingesteld. Een expliciet opgegeven, onleesbaar of
ongeldig bestand schakelt MQTT uit met een foutmelding; P1 en CSV blijven
werken. Controleer het journal of stderr na het starten.

```sh
POWERLOG_MQTT_CONFIG=/etc/powerlog/mqtt.conf ./build/powerlog /dev/serial0 ./logs
```

`mqtt.qos` ondersteunt 0, 1 en 2. `mqtt.retain` moet `false` zijn voor state;
status en last will zijn altijd retained. Na een verbinding wordt online-status
verstuurd; bij afsluiten of onverwacht wegvallen publiceert de broker de
offline-last-will. Het netwerk draait op een aparte thread met exponentiële
reconnect-backoff. Er is maximaal één bericht in de MQTT-client onderweg; bij
een verbroken verbinding worden geen oude berichten opnieuw opgebouwd.

## Meetwaarden en onderwerpen

Het basis-onderwerp is standaard `powerlog/grid`:

* `powerlog/grid/state`: niet-retained JSON, maximaal eenmaal per ingestelde
  `mqtt.publish_interval_ms`, uitsluitend na een volledig CRC-geldig telegram
  met alle zes verplichte vermogenswaarden. Een snellere meter wordt
  samengevoegd tot de laatst ontvangen snapshot.
* `powerlog/grid/status`: retained JSON met `online`, `valid_p1`, `version` en
  een UTC-tijdstempel. De last will bevat `{"online":false}`. `valid_p1` wordt
  na `mqtt.stale_timeout_ms` zonder bruikbare snapshot `false`. Een ontbrekende
  meting wordt nooit als 0 W gepubliceerd.

De timestamp geeft het moment aan waarop PowerLog de snapshot verwerkt, niet de
klok van de meter. De sequence begint opnieuw bij iedere PowerLog-start.
Verouderde waarden worden niet opnieuw verstuurd; bij een verse meting herstelt
de status automatisch. Er is geen frequentiemeting in de bestaande parser:
`frequency_hz` is `null`.

Alle waarden zijn uit hetzelfde telegram. De gebruikte OBIS-codes zijn:

| Fase | Import kW | Export kW | Stroom A | Spanning V |
|---|---|---|---|---|
| L1 | `1-0:21.7.0` | `1-0:22.7.0` | `1-0:31.7.0` | `1-0:32.7.0` |
| L2 | `1-0:41.7.0` | `1-0:42.7.0` | `1-0:51.7.0` | `1-0:52.7.0` |
| L3 | `1-0:61.7.0` | `1-0:62.7.0` | `1-0:71.7.0` | `1-0:72.7.0` |

Per fase geldt `(import - export) * 1000` W; totaalvermogen is de som van de
drie fasen. Positief betekent netimport; negatief betekent injectie. De
optionele totale meterstanden zijn `1-0:1.8.1 + 1-0:1.8.2` voor import en
`1-0:2.8.1 + 1-0:2.8.2` voor export, alleen als beide standen in hetzelfde
telegram aanwezig zijn. Ontbrekende optionele waarden worden `null`. Eenheden
en eindigheid worden voor MQTT gecontroleerd.

## Live controleren

Start PowerLog met een aangesloten P1-meter en abonneer in een andere terminal:

```sh
mosquitto_sub -h localhost -p 1883 -u powerlog \
  -P "$(cat /etc/powerlog/mqtt-password)" -t 'powerlog/grid/#' -v
```

Het wachtwoord staat hiermee niet letterlijk in de shellgeschiedenis, maar
`-P` maakt het tijdelijk zichtbaar in de procesargumenten. Gebruik dit alleen
op een vertrouwd systeem. Stop de abonnee met Ctrl+C. Controleer dat ongeveer
eenmaal per seconde een state verschijnt en dat L1 + L2 + L3 gelijk is aan
`power_w`. Verwijder de P1-verbinding tijdelijk en controleer de stale-status;
herstel de verbinding en controleer herstel. Een brokergat moet de bestaande
P1- en CSV-verwerking niet stoppen.

Bij geen berichten: controleer `mqtt.enabled`, het configuratiepad, de
toegangsrechten, MQTT-gebruikersnaam, de broker en de PowerLog-foutmeldingen.
Een CRC-fout, onvolledig telegram of ontbrekend fasevermogen levert geen
geldige state op. De geautomatiseerde tests vervangen geen controle met uw
eigen meter en broker.
