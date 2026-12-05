# Przypięty toolkit FX3U (wheel)

`fx3u_toolkit-*.whl` to zbudowany pakiet projektu [plc-workbench](https://github.com/vova5049/plc-workbench)
(kompilator IL i CSV, deasembler, symulator skanu, klient portu programującego). Commit źródłowy i SHA-256: `manifest.json`.

Narzędzia tego repo ładują go przez `tools/toolkit_wheel.py`, który przed użyciem sprawdza SHA-256 pliku.
Polecenia toolkitu: `python3 tools/fx_cli.py --help`. Zmiany kodu toolkitu rób w plc-workbench, potem podmień wheel
i manifest jednym commitem.
