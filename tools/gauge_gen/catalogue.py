"""Writes schema/gauge_catalogue/: types.json, design_rules.json, the example screens and EDITOR_NOTES.md.
The unit table, palettes, slots and content shapes come from gen.py. Every screen is checked against the
safe circle and the overlap rule before it is written.

Usage: python3 catalogue.py <repo_root>
"""
import json, math, os, re, shutil, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import gen
UNITS = gen.UNITS
ORIGIN_TARGET_KINDS = ('dial', 'bar', 'dual')
NO_THRESHOLD_KINDS = ('lamp', 'gforce')
INNER_CLEAR_RATIO = 0.36      # of the dial size: how far from a dial's centre another widget's content may reach

def compact(o, ind=0, width=230):
    s = json.dumps(o, ensure_ascii=False)
    if len(s) + ind <= width or not isinstance(o, (dict, list)) or not o: return s
    pad = ' ' * (ind + 1)
    if isinstance(o, dict): return '{\n' + ',\n'.join(pad + json.dumps(k, ensure_ascii=False) + ': ' + compact(v, ind + 1, width) for k, v in o.items()) + '\n' + ' ' * ind + '}'
    return '[\n' + ',\n'.join(pad + compact(v, ind + 1, width) for v in o) + '\n' + ' ' * ind + ']'
def wj(path, obj): gen.wr(path, compact(obj) + '\n')

def d(mn, mx, dec, **kw):
    r = {'min': mn, 'max': mx, 'decimals': dec, 'dirty_epsilon': [1, 0.1, 0.01, 0.001][dec]}; r.update(kw); return r
PRESETS = {
 'boost': ('pressure_boost', {'bar': d(-1, 2, 2, origin=0, warn_hi=1.8), 'psi': d(-15, 30, 1, origin=0, warn_hi=26), 'kPa': d(0, 300, 0, origin=101, warn_hi=280)}),
 'coolant': ('temperature', {'degC': d(40, 130, 0, warn_hi=110), 'degF': d(100, 270, 0, warn_hi=230)}),
 'intake': ('temperature', {'degC': d(0, 80, 0, warn_hi=60), 'degF': d(30, 180, 0, warn_hi=140)}),
 'egt': ('temperature', {'degC': d(400, 1000, 0, warn_hi=900), 'degF': d(750, 1850, 0, warn_hi=1650)}),
 'oil_pressure': ('pressure_fluid', {'bar': d(0, 9, 1, warn_lo=1.0), 'psi': d(0, 130, 0, warn_lo=15), 'kPa': d(0, 900, 0, warn_lo=100)}),
 'rpm': ('rotation', {'rpm': d(0, 9000, 0, warn_hi=7500)}),
 'rpm_pull': ('rotation', {'rpm': d(2000, 7000, 0)}),
 'speed': ('speed', {'kph': d(0, 300, 0), 'mph': d(0, 190, 0)}),
 'percent': ('percent', {'pct': d(0, 100, 0)}),
 'duty': ('percent', {'pct': d(0, 100, 0, warn_hi=85)}),
 'voltage': ('voltage', {'V': d(10, 16, 1, warn_lo=11.8, warn_hi=15.0)}),
 'mixture': ('mixture', {'afr': d(10, 18, 1, origin=14.7, target=11.5), 'lambda': d(0.68, 1.22, 2, origin=1.0, target=0.78)}),
 'accel': ('acceleration', {'g': d(-1.5, 1.5, 2)}),
}

def ch(role, preset, signal, proposed=False):
    q = PRESETS[preset][0]
    return {'role': role, 'value_type': 'f32', 'quantity': q, 'source_unit': UNITS[q]['dictionary_unit'], 'example_signal': signal, 'proposed': proposed, 'preset': preset}
def lamp_ch(role, signal):
    return {'role': role, 'value_type': 'bool', 'quantity': 'boolean', 'source_unit': 'bool', 'example_signal': signal, 'proposed': False, 'preset': None}
def T(type_id, name, purpose, built_as, channels, min_w, min_h, today):
    return {'type_id': type_id, 'name': name, 'purpose': purpose, 'built_as': built_as, 'channels': channels, 'min_size_px': [min_w, min_h], 'runs_on_current_dictionary': today}
FV = ['show_value', 'show_label']
RS = gen.RIM_SLOTS
TYPES = [
 T('boost_centre_zero', 'Boost, centre-zero arc', 'Signed pressure around atmospheric, with peak hold.', {'kind': 'dial', 'variant': 0, 'flags': FV + ['show_peak']}, [ch('arc', 'boost', 'map_kpa')], 120, 120, True),
 T('sweep_arc', 'Sweep arc', 'One fast value over the full sweep.', {'kind': 'dial', 'variant': 0, 'flags': FV}, [ch('arc', 'oil_pressure', 'oil_pressure_kpa', True)], 120, 120, False),
 T('semicircle_arc', 'Semicircle arc', 'One slow value over a 180 degree scale, with room below for a second widget.', {'kind': 'dial', 'variant': 1, 'flags': FV}, [ch('arc', 'coolant', 'coolant_c')], 120, 120, True),
 T('big_number', 'Big number', 'One value as large as the face allows.', {'kind': 'number', 'flags': FV + ['show_peak']}, [ch('value', 'intake', 'intake_air_c')], 96, 64, True),
 T('linear_bars', 'Linear bars', 'Three horizontal bars for percentages.', {'recipe': [
     {'kind': 'bar', 'variant': 0, 'flags': FV, 'slot': [0.17, 0.20, 0.66, 0.20], 'channel': 0}, {'kind': 'bar', 'variant': 0, 'flags': FV, 'slot': [0.17, 0.43, 0.66, 0.20], 'channel': 1},
     {'kind': 'bar', 'variant': 0, 'flags': FV, 'slot': [0.17, 0.66, 0.66, 0.20], 'channel': 2}]},
   [ch('bar 1', 'percent', 'throttle_pct'), ch('bar 2', 'duty', 'injector_duty_pct', True), ch('bar 3', 'percent', 'ethanol_pct', True)], 240, 240, False),
 T('dual_arcs', 'Dual arcs', 'Two related values on concentric arcs.', {'kind': 'dual', 'flags': FV}, [ch('outer arc', 'boost', 'map_kpa'), ch('inner arc', 'mixture', 'wideband_lambda', True)], 200, 200, False),
 T('column_set', 'Column set', 'One column per cylinder; the highest is marked. All channels share one conversion and one scale.', {'kind': 'columns', 'flags': FV},
   [ch('cylinder %d' % (i + 1), 'egt', 'egt_%d_c' % (i + 1), True) for i in range(4)], 200, 200, False),
 T('gforce_circle', 'G-force circle', 'Lateral and longitudinal acceleration as a dot with a trail.', {'kind': 'gforce', 'flags': ['show_value', 'show_peak'], 'param': 8},
   [ch('lateral', 'accel', 'accel_lat_g', True), ch('longitudinal', 'accel', 'accel_long_g', True)], 180, 180, False),
 T('strip_chart', 'Strip chart', 'One value over the last 30 seconds.', {'kind': 'strip', 'flags': FV + ['show_peak'], 'param': 30}, [ch('trace', 'boost', 'map_kpa')], 200, 160, True),
 T('xy_trace', 'XY trace', 'One value against another, compared with a saved run.', {'kind': 'xy', 'flags': FV}, [ch('x axis', 'rpm_pull', 'engine_rpm'), ch('y axis', 'boost', 'map_kpa')], 200, 200, True),
 T('number_with_bar', 'Number with bar', 'An exact value above a bar that shows deviation from an origin. Origin and target apply to the bar only.', {'recipe': [
     {'kind': 'number', 'flags': FV, 'slot': [0.10, 0.14, 0.80, 0.42], 'channel': 0}, {'kind': 'bar', 'variant': 0, 'flags': [], 'slot': [0.12, 0.58, 0.76, 0.22], 'channel': 0}]},
   [ch('value and bar', 'mixture', 'wideband_lambda', True)], 220, 220, False),
 T('quad_split', 'Quad split', 'Four slow values, each with a small level bar.', {'recipe': [
     {'kind': 'number', 'flags': FV + ['show_level_bar'], 'slot': [0.09, 0.17, 0.40, 0.31], 'channel': 0}, {'kind': 'number', 'flags': FV + ['show_level_bar'], 'slot': [0.51, 0.17, 0.40, 0.31], 'channel': 1},
     {'kind': 'number', 'flags': FV + ['show_level_bar'], 'slot': [0.09, 0.52, 0.40, 0.31], 'channel': 2}, {'kind': 'number', 'flags': FV + ['show_level_bar'], 'slot': [0.51, 0.52, 0.40, 0.31], 'channel': 3}]},
   [ch('top left', 'coolant', 'coolant_c'), ch('top right', 'intake', 'intake_air_c'), ch('bottom left', 'voltage', 'control_module_voltage_v'), ch('bottom right', 'speed', 'vehicle_speed')], 300, 300, True),
 T('rim_ring_centre', 'Rim ring with centre', 'A fast value on the rim, a second value large in the centre.', {'recipe': [
     {'kind': 'dial', 'variant': 0, 'flags': [], 'slot': RS[0], 'channel': 0}, {'kind': 'number', 'flags': FV, 'slot': RS[1], 'channel': 1}, {'kind': 'number', 'flags': ['show_value'], 'slot': RS[2], 'channel': 0}],
     'recipe_needle_dial': [{'kind': 'dial', 'variant': 0, 'flags': [], 'slot': gen.RIM_SLOTS_NEEDLE[0], 'channel': 0}, {'kind': 'number', 'flags': FV, 'slot': gen.RIM_SLOTS_NEEDLE[1], 'channel': 1}]},
   [ch('rim', 'rpm', 'engine_rpm'), ch('centre', 'speed', 'vehicle_speed')], 300, 300, True),
 T('status_lamp', 'Status lamp', 'A boolean signal as a lit shape with a label. Added to the 13; not on the canvas.', {'kind': 'lamp', 'flags': ['show_label']}, [lamp_ch('lamp', 'mil_on')], 48, 48, True),
]

def chan(kind, label, signal, preset, unit):
    q, table = PRESETS[preset]; u = UNITS[q]['options'][unit]; dd = table[unit]
    c = {'label': label, 'signal': signal, 'source_unit': UNITS[q]['dictionary_unit'], 'unit': unit, 'gain': u['gain'], 'offset': u['offset'],
         'min': dd['min'], 'max': dd['max'], 'decimals': dd['decimals'], 'dirty_epsilon': dd['dirty_epsilon']}
    keys = ([] if kind in NO_THRESHOLD_KINDS else ['warn_lo', 'warn_hi']) + (['origin', 'target'] if kind in ORIGIN_TARGET_KINDS else [])
    for k in keys:
        if k in dd: c[k] = dd[k]
    return c
def lamp_chan(label, signal):
    c = {'label': label, 'signal': signal, 'source_unit': 'bool'}
    for k in ('unit', 'gain', 'offset', 'min', 'max', 'decimals', 'dirty_epsilon'): c[k] = None
    return c
def W(kind, bounds, channels, type_ref, flags=FV, **kw):
    w = {'kind': kind, 'style': 0, 'bounds': bounds, 'type_ref': type_ref, 'channels': channels, 'flags': flags}; w.update(kw); return w

def style_record(style_id, palette_id):
    st = [s for s in gen.STYLES if s['style_id'] == style_id][0]; pal = [p for p in st['palettes'] if p['palette_id'] == palette_id][0]
    return {'style_id': style_id, 'palette_id': palette_id, 'font_id': pal['font_id'], 'roles': dict(zip(gen.ROLES, pal['roles']))}

def check(name, style_id, widgets):
    """The editor's rules, applied to an example screen: safe circle on content shapes, and the dial overlap rule."""
    gen.set_style([s for s in gen.STYLES if s['style_id'] == style_id][0]); problems = []
    dials = [w for w in widgets if w['kind'] in ('dial', 'dual')]
    for i, w in enumerate(widgets):
        far = gen.farthest(w['bounds'], w['kind'], w.get('variant', 0), tuple(w['flags']))
        if far > gen.SAFE_R + 0.6: problems.append('%s widget %d (%s): content reaches %.0f px, safe radius is %d' % (name, i, w['kind'], far, gen.SAFE_R))
        for dl in dials:
            if dl is w: continue
            bx, by, bw, bh = dl['bounds']; S = min(bw, bh); cx, cy = bx + bw / 2.0, by + bh / 2.0; reach = 0
            for sh in gen.content_shapes(w['kind'], w.get('variant', 0), tuple(w['flags'])):
                e = gen.shape_extent(w['bounds'], sh)
                reach = max([reach] + ([math.hypot(e[1] - cx, e[2] - cy) + e[3]] if e[0] == 'circle' else [math.hypot(px - cx, py - cy) for px in (e[1], e[1] + e[3]) for py in (e[2], e[2] + e[4])]))
            inside = all(bx <= px <= bx + bw and by <= py <= by + bh for px in (w['bounds'][0], w['bounds'][0] + w['bounds'][2]) for py in (w['bounds'][1], w['bounds'][1] + w['bounds'][3]))
            if inside and reach > INNER_CLEAR_RATIO * S + 0.6: problems.append('%s widget %d (%s): reaches %.0f px from the dial centre, %.0f allowed' % (name, i, w['kind'], reach, INNER_CLEAR_RATIO * S))
    return problems

def type_check(name, widgets):
    """Each widget of an example screen is what its type builds: the kind, variant, flags and param of a
    recipe item, at least that item's minimum size in every style (fine_line's minimum is 1.25 times).
    So the Console loads every example widget as part of a predefined gauge."""
    problems = []; factors = sorted(set([1.0] + [float(m) for st in gen.STYLES for m in re.findall(r'multiplied by (\d+(?:\.\d+)?)', ' '.join(rules()['style_exceptions'][st['style_id']]))]))
    for i, w in enumerate(widgets):
        t = [t for t in TYPES if t['type_id'] == w['type_ref']][0]; b = t['built_as']
        items = [it for key in ('recipe', 'recipe_needle_dial') for it in b.get(key, [])] or [dict(b, slot=[0, 0, 1, 1])]
        same = [it for it in items if it['kind'] == w['kind'] and it.get('variant', 0) == w.get('variant', 0) and sorted(it['flags']) == sorted(w['flags']) and it.get('param', 0) == w.get('param', 0)]
        if not same: problems.append('%s widget %d (%s): not what %s builds' % (name, i, w['kind'], t['type_id'])); continue
        for f in factors:
            mw = min(math.ceil(it['slot'][2] * t['min_size_px'][0] * f - 1e-9) for it in same); mh = min(math.ceil(it['slot'][3] * t['min_size_px'][1] * f - 1e-9) for it in same)
            if w['bounds'][2] < mw or w['bounds'][3] < mh: problems.append('%s widget %d (%s): %d x %d px, below %d x %d at %.2f times the minimum' % (name, i, w['kind'], w['bounds'][2], w['bounds'][3], mw, mh, f))
    return problems

def px(slot): return [int(round(v * 466)) for v in slot]
ref = lambda r: -0.4 + 2.0 / (1 + math.exp(-(r - 3.7) * 3)) - 0.1 * max(0, r - 5.5)
REF = [[int(2000 + i * 100), round(ref(2 + i * 0.1), 2)] for i in range(51)]

def screens(style_for):
    """style_for(name, default) -> (style_id, palette_id). Returns {name: document}."""
    S = {}
    def add(name, title, default, widgets, note):
        sid, pid = style_for(name, default)
        if sid == 'needle_dial' and name == '04_rim_ring':
            widgets = [widgets[0], dict(widgets[1], bounds=px(gen.RIM_SLOTS_NEEDLE[1]))]
            note = 'Rim ring recipe in needle_dial: the needle sweeps the centre, so the centre value sits below the hub and the readout is dropped.'
        n = sum(len(w['channels']) for w in widgets); assert n <= 16 and len(widgets) <= 8
        S[name] = ({'format': 2, 'panel': {'width': 466, 'height': 466, 'shape': 'round'}, 'styles': [style_record(sid, pid)],
                    'views': [{'name': title, 'widgets': widgets}], 'channel_count': n, 'note': note}, sid)
    add('01_big_dial', 'BOOST', ('rounded_ring', 'activity_rings'),
        [W('dial', [0, 0, 466, 466], [chan('dial', 'BOOST', 'map_kpa', 'boost', 'bar')], 'boost_centre_zero', FV + ['show_peak'], variant=0)], 'One full-face dial. Boost in bar from map_kpa.')
    add('02_two_up', 'ENGINE', ('needle_dial', 'motorsport_classic'),
        [W('dial', [10, 123, 220, 220], [chan('dial', 'COOLANT', 'coolant_c', 'coolant', 'degC')], 'semicircle_arc', variant=1),
         W('dial', [236, 123, 220, 220], [chan('dial', 'VOLTS', 'control_module_voltage_v', 'voltage', 'V')], 'sweep_arc', variant=0),
         W('number', [153, 40, 160, 80], [chan('number', 'KM/H', 'vehicle_speed', 'speed', 'kph')], 'big_number', FV + ['show_peak']),
         W('lamp', [183, 364, 100, 60], [lamp_chan('MIL', 'mil_on')], 'status_lamp', ['show_label'])],
        'Two 220 px dials side by side, speed above, MIL lamp below. The lamp is 60 px tall, the minimum in every style. The lamp channel has no numbers: its numeric fields are null.')
    add('03_quad_split', 'VITALS', ('rounded_ring', 'soft_slate'),
        [W('number', px(s), [chan('number', lab, sig, pre, un)], 'quad_split', FV + ['show_level_bar']) for s, lab, sig, pre, un in (
            ([0.09, 0.17, 0.40, 0.31], 'COOLANT', 'coolant_c', 'coolant', 'degC'), ([0.51, 0.17, 0.40, 0.31], 'INTAKE', 'intake_air_c', 'intake', 'degC'),
            ([0.09, 0.52, 0.40, 0.31], 'VOLTS', 'control_module_voltage_v', 'voltage', 'V'), ([0.51, 0.52, 0.40, 0.31], 'KM/H', 'vehicle_speed', 'speed', 'kph'))],
        'Quad split recipe at full face. Rectangle corners lie outside the safe circle; the content shapes lie inside.')
    add('04_rim_ring', 'DRIVE', ('led_segments', 'rally_led'),
        [W('dial', [0, 0, 466, 466], [chan('dial', 'RPM', 'engine_rpm', 'rpm', 'rpm')], 'rim_ring_centre', [], variant=0),
         W('number', px(RS[1]), [chan('number', 'KM/H', 'vehicle_speed', 'speed', 'kph')], 'rim_ring_centre', FV),
         W('number', px(RS[2]), [chan('number', 'RPM', 'engine_rpm', 'rpm', 'rpm')], 'rim_ring_centre', ['show_value'])],
        'Rim ring recipe. Speed takes the centre because the dictionary has no gear signal. engine_rpm is bound twice and counts as two channels.')
    add('05_history_mix', 'BOOST LOG', ('fine_line', 'stealth'),
        [W('strip', [63, 60, 340, 220], [chan('strip', 'BOOST', 'map_kpa', 'boost', 'bar')], 'strip_chart', FV + ['show_peak'], param=30),
         W('number', [88, 292, 140, 100], [chan('number', 'INTAKE', 'intake_air_c', 'intake', 'degC')], 'big_number', FV + ['show_peak']),
         W('number', [238, 292, 140, 100], [chan('number', 'THROTTLE', 'throttle_pct', 'percent', 'pct')], 'big_number', FV + ['show_peak'])], 'A history kind above two numbers.')
    add('06_xy_pull', 'PULL', ('glow_arc', 'neon_grid'),
        [W('xy', [0, 0, 466, 466], [chan('xy', 'RPM', 'engine_rpm', 'rpm_pull', 'rpm'), chan('xy', 'BOOST', 'map_kpa', 'boost', 'bar')], 'xy_trace', FV, reference_run=REF)],
        'XY trace with a 51-point reference run built by the Console. Run points are in display units: rpm, bar.')
    return S

KINDS = ['dial', 'number', 'bar', 'lamp', 'dual', 'columns', 'gforce', 'strip', 'xy']
def rules():
    B = gen.OVERLAYS['degraded_badge']; N = gen.OVERLAYS['built_in_layout_notice']
    TH = 'optional, per channel, inside the scale; warn_lo below warn_hi'
    return {
     'rules_version': 2, 'output_path': 'schema/gauge_catalogue/',
     'limits': {'widgets_per_view': 8, 'views': 8, 'channels_per_view': 16, 'channels_per_widget': 8, 'styles_per_bundle': 16, 'label_max_chars': 15, 'label_charset': 'printable ASCII', 'value_max_chars': 5},
     'locked': {'rule': 'Everything tagged T1 in style.json is locked. This list is for display in the editor, not a second source of truth.',
                'items': ['indicator_mode', 'track and indicator widths', 'inset_ratio', 'end_caps', 'glow layers', 'segment and tick counts', 'needle shape', 'part positions', 'part-to-role mapping', 'font size steps', 'size_steps', 'content_shape', 'state appearance']},
     'adjustable_by_kind': {
       'dial': {'variant': {'values': [0, 1], 'default': 0, 'meaning': '0 = the full sweep, 1 = a 180 degree sweep'}, 'flags': {'show_value': True, 'show_label': True, 'show_peak': False},
                'warn_lo': TH, 'warn_hi': TH, 'target': 'optional, per channel, inside the scale', 'origin': 'optional, per channel, inside the scale; default 0 if the scale spans 0, else min'},
       'number': {'flags': {'show_value': True, 'show_label': True, 'show_peak': False, 'show_level_bar': False}, 'warn_lo': TH, 'warn_hi': TH},
       'bar': {'variant': {'values': [0, 1], 'default': 0, 'meaning': '0 = horizontal, 1 = vertical'}, 'flags': {'show_value': True, 'show_label': True}, 'warn_lo': TH, 'warn_hi': TH,
               'target': 'optional, per channel', 'origin': 'optional, per channel; same default rule as dial'},
       'lamp': {'flags': {'show_label': True}, 'channel': 'boolean signal, source_unit bool; unit, gain, offset, min, max, decimals and dirty_epsilon are unset'},
       'dual': {'channels': {'count': 2}, 'flags': {'show_value': True, 'show_label': True}, 'warn_lo': TH, 'warn_hi': TH, 'target': 'optional, per channel', 'origin': 'optional, per channel'},
       'columns': {'channels': {'min': 2, 'max': 8, 'shared_on_every_channel': ['source_unit', 'unit', 'gain', 'offset', 'min', 'max', 'decimals', 'dirty_epsilon']},
                   'flags': {'show_value': True, 'show_label': True}, 'warn_lo': 'optional, on channel 0 only; applies to every column', 'warn_hi': 'optional, on channel 0 only; applies to every column'},
       'gforce': {'channels': {'count': 2, 'quantity': 'acceleration'}, 'scale': {'max_g': {'min': 1.0, 'max': 2.5, 'default': 1.5}},
                  'param': {'meaning': 'trail length in samples', 'min': 4, 'max': 16, 'default': 8}, 'flags': {'show_value': True, 'show_peak': True}},
       'strip': {'param': {'meaning': 'window in seconds', 'min': 10, 'max': 300, 'default': 30}, 'flags': {'show_value': True, 'show_label': True, 'show_peak': True}, 'warn_lo': TH, 'warn_hi': TH},
       'xy': {'channels': {'count': 2}, 'reference_run': {'points': {'min': 2, 'max': 51}, 'optional': True, 'units': 'display units of the two channels'},
              'flags': {'show_value': True, 'show_label': True}, 'warn_lo': TH + '; the warning state follows the y channel', 'warn_hi': TH + '; the warning state follows the y channel'}},
     'field_rules': {'thresholds_not_offered_on': list(NO_THRESHOLD_KINDS), 'origin_and_target_offered_on': list(ORIGIN_TARGET_KINDS),
                     'preset_fields_a_kind_does_not_take': 'A preset may carry origin, target or thresholds. The editor drops the ones the kind does not take when it fills a channel.',
                     'preset_quantity': 'Each preset names its quantity. The editor offers a preset only on a channel of that quantity.'},
     'scale_rules': ['min < max', 'decimals 0 to 3', 'the widest formatted value, sign included, is at most value_max_chars', 'a 5-character value uses one font step smaller than a 4-character value',
                     'changing the unit or rebinding to a signal of another quantity resets min, max, decimals, dirty_epsilon, thresholds, target and origin to that unit\'s preset'],
     'color_rules': {'free_hex': False, 'per_widget_colour': False, 'to_colour_a_widget_differently': 'add another style record; it counts against styles_per_bundle',
                     'palette_switch_within_style': 'always allowed', 'palette_from_another_style': 'allowed; the palette keeps its own font_id; the editor marks it as not tuned for this style',
                     'light_palette': 'allowed; the editor warns about night glare and notes the firmware brightness cap', 'first_palette_offered': 'the style\'s dark default'},
     'layout_rules': {'snap_px': 2, 'safe_circle': {'cx': 233, 'cy': 233, 'r': gen.SAFE_R},
                      'content_shape': 'schema/gauge_styles/<style_id>/style.json, kinds.<kind>.content_shape. It is the outer edge of what the kind draws, per style.',
                      'inside_safe_circle': 'every content shape of every widget lies inside the safe circle: block. The bounds rectangle is not checked.',
                      'min_gap_px': 6, 'gap_applies_to': 'content shapes of widgets that are not allowed to overlap: warn',
                      'allowed_overlap': 'a widget whose bounds lie inside a dial or dual may overlap it when every content shape of that widget stays within %.2f of the dial size from the dial centre' % INNER_CLEAR_RATIO,
                      'other_overlap': 'warn', 'too_small': 'below the type\'s min_size_px: block. Between size steps: allow, and list the parts that are dropped',
                      'reserved_zones': [{'for': 'degraded_badge', 'shape': 'circle', 'cx': B['cx'], 'cy': B['cy'], 'r': B['r'], 'applies_to': 'every layout',
                                          'rule': 'warn, never block, when a content shape of a widget enters the zone. The badge is drawn last, on top.'},
                                         {'for': 'built_in_layout_notice', 'shape': 'rect', 'bounds': N['zone'], 'applies_to': 'the built-in layout only', 'rule': 'not checked on user layouts'}]},
     'style_exceptions': {
       'needle_dial': ['The needle sweeps the centre, so nothing may overlap a dial there. The rim-ring recipe uses recipe_needle_dial from types.json: the centre number sits below the hub and the readout is dropped.',
                       'dual is drawn with fill arcs, not two needles.', 'The dial sweeps 240 degrees, not 270.'],
       'glow_arc': [], 'rounded_ring': [], 'flat_block': [],
       'led_segments': ['Arc resolution is the scale span divided by 54. The editor shows the value of one segment next to the scale fields.'],
       'tick_scale': ['Palettes are single-hue. accent2 differs from accent only in lightness, so dual and the xy reference run are offered with a warning.'],
       'fine_line': ['min_size_px is multiplied by 1.25 for every type. Lines are too thin to read below that.']},
     'toolbox': {'order': [t['type_id'] for t in TYPES], 'default_size_px': {t['type_id']: ([466, 466] if t['type_id'] != 'status_lamp' else [100, 60]) for t in TYPES}, 'custom_kinds': KINDS, 'same_for_all_styles': True},
    }

def main():
    out = os.path.join(sys.argv[1], 'schema', 'gauge_catalogue'); here = os.path.dirname(os.path.abspath(__file__)); problems = []
    wj(os.path.join(out, 'types.json'), {'catalogue_version': 2, 'output_path': 'schema/gauge_catalogue/', 'max_size_px': [466, 466], 'thumbnail': 'thumbs/<type_id>-<style_id>.svg',
        'units': UNITS, 'presets': {k: {'quantity': q, 'by_unit': t} for k, (q, t) in PRESETS.items()}, 'types': TYPES,
        'notes': ['quantity is a catalogue concept, not a dictionary field. The Console lists signals for a channel by dictionary_unit. pressure_boost and pressure_fluid both take kPa and differ only in the offset of the unit option.',
                  'source_unit on a channel is the dictionary_unit of its quantity. If the dictionary carries the signal in another unit, the channel is unavailable and the gain is not applied.',
                  'dirty_epsilon is in the display unit: the smallest change that repaints the widget.',
                  'A preset names its quantity and holds one default set per unit option, in the display unit. origin and target reach only dial, bar and dual channels; thresholds reach every kind except lamp and gforce.',
                  'A lamp channel has preset null. Its unit, gain, offset, scale and dirty_epsilon are unset.',
                  'proposed: true means the signal is not in the current dictionary; the widget shows unavailable until it is. proposed_unit: true marks a unit the dictionary does not use yet.',
                  'min_size_px values are proposals until tested on the board.']})
    wj(os.path.join(out, 'design_rules.json'), rules())
    for name, (doc, sid) in screens(lambda nm, default: default).items():
        problems += check(name, sid, doc['views'][0]['widgets']) + type_check(name, doc['views'][0]['widgets']); wj(os.path.join(out, 'screens', name + '.json'), doc)
    for name, (doc, sid) in screens(lambda nm, default: ('rounded_ring', 'activity_rings')).items():
        problems += check('rounded_ring/' + name, sid, doc['views'][0]['widgets']) + type_check('rounded_ring/' + name, doc['views'][0]['widgets']); wj(os.path.join(out, 'screens', 'rounded_ring', name + '.json'), doc)
    shutil.copyfile(os.path.join(here, 'EDITOR_NOTES.md'), os.path.join(out, 'EDITOR_NOTES.md'))
    for t in TYPES:      # every type at its default size passes the safe-circle check in every style
        for st in gen.STYLES:
            if t['type_id'] == 'status_lamp': continue
            b = t['built_as']; parts = b.get('recipe_needle_dial' if st['style_id'] == 'needle_dial' and 'recipe_needle_dial' in b else 'recipe') or [dict(b, slot=[0, 0, 1, 1])]
            problems += check('%s in %s' % (t['type_id'], st['style_id']), st['style_id'], [dict(kind=w['kind'], bounds=[v * 466 for v in w['slot']], variant=w.get('variant', 0), flags=w['flags']) for w in parts])
    print('\n'.join(problems) if problems else 'catalogue written; every screen and every default type passes the layout checks')
    if problems: sys.exit(1)

if __name__ == '__main__':
    main()
