# Słownik pojęć

[English](../manual/08-glossary.md) · **Polski** <!-- tylko-md -->

Znaczenie słów i skrótów używanych w instrukcji.

| Pojęcie | Znaczenie |
|---|---|
| ACL | Lista uprawnień brokera: które konto czyta i pisze które tematy. |
| Akcja | Co wiersz tabeli robi ze strefami: przełącz, włącz, wyłącz, grupa. |
| Broker | Serwer MQTT (Mosquitto). Przekazuje wiadomości między klientami. |
| CA | Własny urząd certyfikacji. Podpisuje certyfikat brokera. Węzeł ufa tylko jemu. |
| Epoka | Licznik przejść PLC w RUN (D34). Zmiana epoki = nowy stan bazowy. |
| ESP-NOW | Radio Espressif węzeł–węzeł, bez brokera. Węzły muszą być na jednym kanale. |
| Klasyfikator | Część programu PLC, która rozpoznaje typ kliknięcia: 1x, 2x, 3x, długie. |
| Lampka wirtualna | Bit M dla pary (przycisk, typ kliknięcia). Zmienia stan po każdym kliknięciu. |
| Most serwisowy | Dostęp narzędzi PC do portu programującego przez Wi-Fi, TLS-PSK, port 5020. |
| MQTT | Protokół wiadomości publikuj/subskrybuj. |
| Obcy nadawca | Inne urządzenie na porcie programującym (GX Works2, SC-09). |
| OTA | Aktualizacja firmware węzła przez Wi-Fi. |
| Praca 1:1 | Praca awaryjna PLC bez tabeli: kliknięcie 1x przełącza strefę o numerze przycisku. |
| Przekazywanie MINI-DIN | Węzeł przekazuje bajty z linii D2 na D3, gdy obcy nadawca rozmawia z PLC. |
| Retained | Wiadomość, którą broker pamięta i daje każdemu nowemu subskrybentowi. |
| `seq` | Numer kolejny wydania. Węzeł przyjmuje tylko większy niż ostatnio przyjęty (rollback go nie cofa). |
| Stacja | Jeden PLC z węzłem, np. `plc1`. Prefiks tematów `fx3u/<stacja>/`. |
| Strefa | Jedno wyjście Y z lampą. Strefa z = bit stanu M(364 + z). |
| Tabela powiązań | Dane w PLC: co robi każde kliknięcie. Edycja w panelu HA „Powiązania”. |
| TLS-PSK | TLS z kluczem wspólnym zamiast certyfikatu. |
| Węzeł | Płytka XIAO ESP32-C6 w PLC z firmware `fx3u-node`. |
| Wydanie | Podpisany pakiet: program PLC albo manifest firmware. |
| Zatwierdzenie | Zapis D592..D594 po sprawdzonej strefie przejściowej. PLC kopiuje wtedy tabelę. |
| Znacznik | Zapis w pamięci węzła na czas wgrywania programu. Po resecie wymaga naprawy (recover). |
| Przecięta ścieżka R | Ścieżka PCB od wyjścia R układu IC1 do wejścia RX procesora jest przecięta. D2 jest przed cięciem, D3 za nim. |
