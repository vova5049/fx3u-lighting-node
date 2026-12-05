# Instrukcja — utrzymanie (dla serwisu)

Ten plik nie wchodzi do instrukcji ani do PDF.

- Rozdziały: `01-…` … `07-…`, `08-slownik.md` (tworzy skrypt z `docs/slownik.md`).
- Dane dokumentu (tytuł, autor, kolory, rozdziały): `instrukcja.toml`.
- PDF i spisy treści: `python3 tools/build_instrukcja.py` (generator autora poza repo: ścieżka do `build_manual.py` w zmiennej `INSTRUKCJA_PDF_GEN`).
  Tylko spisy w Markdown: `python3 tools/build_instrukcja.py --tylko-md` (też wymaga `INSTRUKCJA_PDF_GEN`).
- Rysunki architektury (SVG): `python3 tools/draw_instrukcja_diagramy.py`. Nie edytuj SVG ręcznie.
- Zdjęcia: `img/foto-*.jpg` — zmniejszone, bez metadanych EXIF (położenie GPS). Nowe zdjęcie przygotuj tak samo
  (`PIL.ImageOps.exif_transpose`, zapis bez `exif=`).
- Styl: ASD-STE100, słownik `docs/slownik.md`.
- Instrukcja jest też README projektu: `README.md` w katalogu głównym prowadzi do tych rozdziałów.
  Nie wpisuj tu danych prywatnych: adresów MAC, nazw kont, haseł, domen VPN, wyników RE GX Works2.
