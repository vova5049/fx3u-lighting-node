# Bezpieczeństwo

Model zagrożeń, certyfikaty i klucze: [docs/instrukcja/07-bezpieczenstwo.md](docs/instrukcja/07-bezpieczenstwo.md).

- Repo nie zawiera kluczy ani haseł. Przed budową firmware zrób własne klucze:
  `python3 tools/fx_release.py keygen` (podpis wydań) i `python3 tools/mqtt_tls_ca.py init` (CA brokera).
  Sekrety węzła: `firmware/fx3u-node/provision/secrets.env` (wzór: `secrets.env.example`, prawa 0600, poza git).
- Adresy w dokumentacji i kodzie (`192.0.2.x`, `broker-host`) są przykładowe (RFC 5737). Zmień je na swoje.
- Projekt steruje fizycznymi wyjściami PLC. Zapis programu do PLC wymaga podpisanego wydania i jawnego polecenia.

Zgłoszenie podatności: GitHub „Report a vulnerability” (prywatnie), nie publiczne issue.
