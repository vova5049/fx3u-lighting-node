# Słownik lokalny (ASD-STE100) — fx3u-lighting-node

[English](glossary.md) · **Polski** <!-- tylko-md -->

Plik dla autorów dokumentów. Nie jest częścią instrukcji. Styl: ASD-STE100 (uproszczony język techniczny).

Dopisz nowy termin tutaj. Kolumna „Nie używaj” jest tylko dla autorów.
`tools/build_instrukcja.py` tworzy z tej tabeli rozdział „Słownik pojęć” (`docs/instrukcja/08-slownik.md`).

| Termin | Znaczenie | Nie używaj |
|---|---|---|
| ACL | Lista uprawnień brokera: które konto czyta i pisze które tematy. | uprawnienia MQTT (ogólnie) |
| Akcja | Co wiersz tabeli robi ze strefami: przełącz, włącz, wyłącz, grupa. | operacja, komenda |
| Broker | Serwer MQTT (Mosquitto). Przekazuje wiadomości między klientami. | serwer MQTT, hub |
| CA | Własny urząd certyfikacji. Podpisuje certyfikat brokera. Węzeł ufa tylko jemu. | root, certyfikat główny |
| Epoka | Licznik przejść PLC w RUN (D34). Zmiana epoki = nowy stan bazowy. | sesja PLC |
| ESP-NOW | Radio Espressif węzeł–węzeł, bez brokera. Węzły muszą być na jednym kanale. | Wi-Fi direct |
| Klasyfikator | Część programu PLC, która rozpoznaje typ kliknięcia: 1x, 2x, 3x, długie. | detektor kliknięć |
| Lampka wirtualna | Bit M dla pary (przycisk, typ kliknięcia). Zmienia stan po każdym kliknięciu. | vbit (w tekście dla człowieka) |
| Most serwisowy | Dostęp narzędzi PC do portu programującego przez Wi-Fi, TLS-PSK, port 5020. | tunel, bridge |
| MQTT | Protokół wiadomości publikuj/subskrybuj. | — |
| Obcy nadawca | Inne urządzenie na porcie programującym (GX Works2, SC-09). | master, kolizja |
| OTA | Aktualizacja firmware węzła przez Wi-Fi. | flashowanie zdalne |
| Praca 1:1 | Praca awaryjna PLC bez tabeli: kliknięcie 1x przełącza strefę o numerze przycisku. | tryb domyślny |
| Przekazywanie MINI-DIN | Węzeł przekazuje bajty z linii D2 na D3, gdy obcy nadawca rozmawia z PLC. | repeater, przekaźnik (to Y) |
| Retained | Wiadomość, którą broker pamięta i daje każdemu nowemu subskrybentowi. | trwała wiadomość |
| `seq` | Numer kolejny wydania. Węzeł przyjmuje tylko większy niż ostatnio przyjęty (rollback go nie cofa). | wersja (to tekst dla człowieka) |
| Stacja | Jeden PLC z węzłem, np. `plc1`. Prefiks tematów `fx3u/<stacja>/`. | sterownik (gdy chodzi o nazwę) |
| Strefa | Jedno wyjście Y z lampą. Strefa z = bit stanu M(364 + z). | obwód, kanał |
| Tabela powiązań | Dane w PLC: co robi każde kliknięcie. Edycja w panelu HA „Powiązania”. | mapa, konfiguracja przycisków |
| TLS-PSK | TLS z kluczem wspólnym zamiast certyfikatu. | — |
| Węzeł | Płytka XIAO ESP32-C6 w PLC z firmware `fx3u-node`. | moduł, ESP, sniffer |
| Wydanie | Podpisany pakiet: program PLC albo manifest firmware. | release (w tekście dla człowieka), paczka |
| Zatwierdzenie | Zapis D592..D594 po sprawdzonej strefie przejściowej. PLC kopiuje wtedy tabelę. | commit (w tekście dla człowieka) |
| Znacznik | Zapis w pamięci węzła na czas wgrywania programu. Po resecie wymaga naprawy (recover). | flaga |
| Przecięta ścieżka R | Ścieżka PCB od wyjścia R układu IC1 do wejścia RX procesora jest przecięta. D2 jest przed cięciem, D3 za nim. | przerwana linia |
