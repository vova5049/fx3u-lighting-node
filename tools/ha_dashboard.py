#!/usr/bin/env python3
"""HA dashboard "Oświetlenie" (YAML mode) for the fx3u-node stations.

    python3 tools/ha_dashboard.py > docs/ha/fx3u-oswietlenie.yaml
Zones are controlled from HA (light.fx3u_<st>_zNN): ON/OFF -> request word D36..D39,
the PLC sets/resets the zone state bit, Y follows it. Y binary sensors stay in the station view.
Zone names: webapp/zones_config.json is the canonical source; today the names are placeholders
("Strefa NN"), so the dashboard shows "Strefa NN · Yxx". Station list: STATIONS below.
"""
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'stations'))
from config import AREAS, zone_info, button_info  # noqa: E402  (names and rooms, owner 2026-12-03)

# (node station name, label, place, colour, icon). The colour and the number icon mark every screen of
# one PLC (header card, tab icon), so PLC1 and PLC2 do not look alike.
STATIONS = [('plc1', 'PLC1', 'Stacja 1', '#1e88e5', 'mdi:numeric-1-box'),
            ('plc2', 'M1', 'Mieszkanie 1', '#f4511e', 'mdi:numeric-2-box')]  # owner 2026-12-04: M1 = PLC2
N = 24


def y_name(i):
    """FX octal address of output/input i (Y0..Y7, Y10..Y17, Y20..Y27)."""
    return '%o' % i


def zone_tile(st, i):
    name, _ = zone_info(st.upper(), i)
    return {'type': 'tile', 'entity': f'light.fx3u_{st}_z{i:02d}', 'name': f'{name} · Y{y_name(i)}',
            'icon': 'mdi:lightbulb', 'color': 'amber', 'tap_action': {'action': 'toggle'},
            'features_position': 'inline', 'grid_options': {'columns': 4}}


def button_tile(st, i):
    name, _ = button_info(st.upper(), i)
    return {'type': 'tile', 'entity': f'binary_sensor.fx3u_{st}_x{y_name(i)}', 'name': f'X{y_name(i)} · {name}',
            'icon': 'mdi:gesture-tap-button', 'grid_options': {'columns': 4}}


def area_sections(st, label):
    """One section per room (zones, then the buttons of that room); the rest under 'Inne'."""
    areas = AREAS.get(st.upper(), []) + ['Inne']
    out = []
    for a in areas:
        zs = [i for i in range(N) if zone_info(st.upper(), i)[1] == a]
        bs = [i for i in range(N) if button_info(st.upper(), i)[1] == a]
        if not zs and not bs:
            continue
        cards = [{'type': 'heading', 'heading': f'{a}' if a != 'Inne' else f'{label} · strefy bez opisu',
                  'icon': 'mdi:floor-plan' if a != 'Inne' else 'mdi:lightbulb-group'}]
        cards += [zone_tile(st, i) for i in zs]
        if bs and a != 'Inne':
            cards += [{'type': 'heading', 'heading': 'Przyciski', 'heading_style': 'subtitle'}]
            cards += [button_tile(st, i) for i in bs]
        out.append({'type': 'grid', 'column_span': 2, 'cards': cards})
    return out


def other_buttons(st, label):
    bs = [i for i in range(N) if button_info(st.upper(), i)[1] == 'Inne']
    return {'type': 'grid', 'column_span': 2, 'cards': [
        {'type': 'heading', 'heading': f'{label} · przyciski bez opisu (wejścia X)', 'icon': 'mdi:gesture-tap-button'}]
        + [button_tile(st, i) for i in bs]}


def node_cards(st, label):
    return [
        {'type': 'tile', 'entity': f'binary_sensor.fx3u_{st}_run', 'name': f'{label} RUN', 'color': 'green'},
        {'type': 'tile', 'entity': f'sensor.fx3u_{st}_link', 'name': 'Łącze PLC'},
        {'type': 'tile', 'entity': f'binary_sensor.fx3u_{st}_problem', 'name': 'PLC wymaga naprawy', 'color': 'red'},
        {'type': 'entities', 'title': f'{label} — stan', 'show_header_toggle': False, 'entities': [
            {'entity': f'sensor.fx3u_{st}_scan', 'name': 'Czas skanu'},
            {'entity': f'sensor.fx3u_{st}_battery', 'name': 'Bateria PLC'},
            {'entity': f'sensor.fx3u_{st}_plc_time', 'name': 'Zegar PLC'},
            {'entity': f'sensor.fx3u_{st}_drift', 'name': 'Odchyłka zegara'},
            {'entity': f'sensor.fx3u_{st}_baud', 'name': 'Prędkość portu'},
            {'entity': f'sensor.fx3u_{st}_err_relay', 'name': 'Przekaźnik błędu (D8004)'},
            {'entity': f'sensor.fx3u_{st}_pwr_fail', 'name': 'Zaniki zasilania'},
            {'entity': f'sensor.fx3u_{st}_tbl_pst', 'name': 'Tabela w PLC (D621: 3 = działa)'},
            {'entity': f'update.fx3u_{st}_program', 'name': 'Program PLC'}]},
        {'type': 'entities', 'title': f'Węzeł {st}', 'show_header_toggle': False, 'entities': [
            {'entity': f'switch.fx3u_{st}_bridge', 'name': 'Przekazywanie MINI-DIN (D2→D3)'},
            {'entity': f'sensor.fx3u_{st}_fwd_bytes', 'name': 'Bajty przekazane z MINI-DIN'},
            {'entity': f'sensor.fx3u_{st}_foreign', 'name': 'Obcy nadawca'},
            {'entity': f'sensor.fx3u_{st}_y_gap_max', 'name': 'Najdłuższa przerwa odczytu Y'},
            {'entity': f'sensor.fx3u_{st}_y_gaps', 'name': 'Przerwy odczytu Y > 5 s'},
            {'entity': f'update.fx3u_{st}_firmware', 'name': 'Firmware węzła'}]},
        {'type': 'custom:fx3u-plc-card', 'station': st, 'part': 'node', 'color': '#607d8b'},
    ]


def dump(o, ind=0):
    """Small YAML writer (no PyYAML on every host)."""
    sp = '  ' * ind
    out = []
    if isinstance(o, dict):
        for k, v in o.items():
            if isinstance(v, (dict, list)) and v:
                out.append(f'{sp}{k}:')
                out.extend(dump(v, ind + 1))
            else:
                out.append(f'{sp}{k}: {scalar(v)}')
    else:
        for v in o:
            if isinstance(v, dict):
                sub = dump(v, ind + 1)
                out.append(f'{sp}- {sub[0].lstrip()}')
                out.extend(sub[1:])
            else:
                out.append(f'{sp}- {scalar(v)}')
    return out


def scalar(v):
    if isinstance(v, bool):
        return 'true' if v else 'false'
    if isinstance(v, int):
        return str(v)
    if v == [] or v == {}:
        return '[]' if v == [] else '{}'
    return '"' + str(v).replace('"', '\\"') + '"'


def plc_card(st, label, place, color, part):
    c = {'type': 'custom:fx3u-plc-card', 'station': st, 'label': f'{label} · {place}', 'color': color,
         'part': part, 'grid_options': {'columns': 'full'}}
    names = {str(i): zone_info(st.upper(), i)[0] for i in range(N) if zone_info(st.upper(), i)[1] != 'Inne'}
    if part == 'links' and names:
        c['names'] = names
    return c


def main():
    overview = []
    for st, label, place, color, icon in STATIONS:
        overview.append({'type': 'grid', 'column_span': 2, 'cards': [
            plc_card(st, label, place, color, 'header'),
            {'type': 'entity-filter', 'state_filter': ['on'], 'show_empty': True,
             'card': {'type': 'glance', 'title': 'Teraz świeci', 'show_state': False, 'columns': 6},
             'entities': [{'entity': f'light.fx3u_{st}_z{i:02d}',
                           'name': zone_info(st.upper(), i)[0] if zone_info(st.upper(), i)[1] != 'Inne'
                           else f'Y{y_name(i)}'} for i in range(N)],
             'grid_options': {'columns': 'full'}}]})
    overview.append({'type': 'grid', 'column_span': 4, 'cards': [
        {'type': 'custom:fx3u-plc-card', 'part': 'map', 'color': '#607d8b', 'grid_options': {'columns': 'full'},
         'stations': [{'station': st, 'color': color} for st, label, place, color, icon in STATIONS]}]})
    views = [{'title': 'Przegląd', 'path': 'przeglad', 'icon': 'mdi:home-lightbulb-outline', 'type': 'sections',
              'max_columns': 4, 'sections': overview}]
    for st, label, place, color, icon in STATIONS:
        views.append({'title': f'{label} · {place}', 'path': f'oswietlenie-{st}', 'icon': icon,
                      'type': 'sections', 'max_columns': 4, 'sections': [
                          {'type': 'grid', 'column_span': 4, 'cards': [plc_card(st, label, place, color, 'header')]},
                          {'type': 'grid', 'column_span': 2, 'cards': [
                              {'type': 'heading', 'heading': f'{label} · przyciski → strefy i WLED (kropka = lampka wirtualna)',
                               'icon': 'mdi:link-variant'}, plc_card(st, label, place, color, 'links')]},
                          *area_sections(st, label),
                          other_buttons(st, label),
                          {'type': 'grid', 'column_span': 2, 'cards': [
                              {'type': 'heading', 'heading': f'{label} · stan PLC i węzła', 'icon': 'mdi:chip'}]
                           + node_cards(st, label)}]})
    doc = {'title': 'Oświetlenie', 'views': views}
    sys.stdout.write('# Generated by tools/ha_dashboard.py; do not edit by hand.\n' + '\n'.join(dump(doc)) + '\n')


if __name__ == '__main__':
    main()
