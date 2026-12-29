"""Gauge style generator. Draws every kind of every style from the constants in this file and writes,
per style, style.json, kinds/*.svg, renders/index.json, NOTES.md and the catalogue thumbnails.
render.py turns the drawings into PNG files. JSON, SVG and PNG come from the same numbers.

Usage: python3 gen.py <repo_root>
"""
import copy, io, json, math, os, sys

REF = 466
SAFE_R = 223
VSTEPS = [140, 84, 44]
LSTEPS = [34, 28, 24, 14]
# needle_dial's numerals, in the palette's value face (D-106): about 40 px at full size.
NSTEPS = [40, 32, 24, 18]
ROLES = ['background', 'foreground', 'accent', 'muted', 'warning', 'track', 'accent2']

def wr(path, text):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with io.open(path, 'w', encoding='utf-8', newline='\n') as f: f.write(text)
def wj(path, obj): wr(path, json.dumps(obj, indent=1, ensure_ascii=False) + '\n')

# ---------------------------------------------------------------- units (shared with catalogue.py)
UNITS = {
 'pressure_boost': {'dictionary_unit': 'kPa', 'options': {
     'bar': {'text': 'bar', 'gain': 0.01, 'offset': -1.013, 'note': 'gauge pressure, fixed 101.3 kPa atmosphere'},
     'psi': {'text': 'psi', 'gain': 0.145038, 'offset': -14.692, 'note': 'gauge pressure, fixed 101.3 kPa atmosphere'},
     'kPa': {'text': 'kPa', 'gain': 1, 'offset': 0, 'note': 'absolute'}}},
 'pressure_fluid': {'dictionary_unit': 'kPa', 'options': {
     'bar': {'text': 'bar', 'gain': 0.01, 'offset': 0}, 'psi': {'text': 'psi', 'gain': 0.145038, 'offset': 0}, 'kPa': {'text': 'kPa', 'gain': 1, 'offset': 0}}},
 'temperature': {'dictionary_unit': 'degC', 'options': {'degC': {'text': '\u00b0C', 'gain': 1, 'offset': 0}, 'degF': {'text': '\u00b0F', 'gain': 1.8, 'offset': 32}}},
 'speed': {'dictionary_unit': 'kph', 'options': {'kph': {'text': 'km/h', 'gain': 1, 'offset': 0}, 'mph': {'text': 'mph', 'gain': 0.621371, 'offset': 0}}},
 'rotation': {'dictionary_unit': 'rpm', 'options': {'rpm': {'text': 'rpm', 'gain': 1, 'offset': 0}}},
 'percent': {'dictionary_unit': 'pct', 'options': {'pct': {'text': '%', 'gain': 1, 'offset': 0}}},
 'voltage': {'dictionary_unit': 'V', 'options': {'V': {'text': 'V', 'gain': 1, 'offset': 0}}},
 'mixture': {'dictionary_unit': 'lambda', 'proposed_unit': True, 'options': {
     'afr': {'text': 'AFR', 'gain': 14.7, 'offset': 0, 'note': 'petrol stoichiometric 14.7'}, 'lambda': {'text': 'lambda', 'gain': 1, 'offset': 0}}},
 'acceleration': {'dictionary_unit': 'g', 'proposed_unit': True, 'options': {'g': {'text': 'g', 'gain': 1, 'offset': 0}}},
 'count': {'dictionary_unit': 'count', 'proposed_unit': True, 'options': {'count': {'text': '', 'gain': 1, 'offset': 0}}},
 'boolean': {'dictionary_unit': 'bool', 'options': {}},
}

# ---------------------------------------------------------------- fonts and styles
def F(fam, w, pkg): return (fam, w, pkg, '%s-latin-%d-normal.woff2' % (pkg, w))
FONTS = {
 'nunito_800': F('Nunito', 800, 'nunito'), 'outfit_500': F('Outfit', 500, 'outfit'), 'inter_600': F('Inter', 600, 'inter'),
 'inter_300': F('Inter', 300, 'inter'), 'manrope_700': F('Manrope', 700, 'manrope'), 'barlow_condensed_600': F('Barlow Condensed', 600, 'barlow-condensed'),
 'oswald_500': F('Oswald', 500, 'oswald'), 'jost_500': F('Jost', 500, 'jost'), 'russo_one_400': F('Russo One', 400, 'russo-one'),
 'orbitron_600': F('Orbitron', 600, 'orbitron'), 'audiowide_400': F('Audiowide', 400, 'audiowide'), 'bebas_neue_400': F('Bebas Neue', 400, 'bebas-neue'),
 'space_grotesk_600': F('Space Grotesk', 600, 'space-grotesk'), 'teko_600': F('Teko', 600, 'teko'), 'saira_condensed_600': F('Saira Condensed', 600, 'saira-condensed'),
 'saira_condensed_700': F('Saira Condensed', 700, 'saira-condensed'), 'share_tech_mono_400': F('Share Tech Mono', 400, 'share-tech-mono'),
 'chakra_petch_600': F('Chakra Petch', 600, 'chakra-petch'), 'jetbrains_mono_500': F('JetBrains Mono', 500, 'jetbrains-mono'),
 'montserrat_500': F('Montserrat', 500, 'montserrat'),
}
LABEL_FONT = 'montserrat_500'
def P(pid, face, font, vs, roles): return dict(palette_id=pid, face=face, font_id=font, value_scale=vs, roles=roles)

COUNT_RULE = "count = length / pitch to the nearest whole number (a tie, or within 1/1000 below one, going up), at least 1, along each track: an arc's centre line over its sweep at arc_pitch_px, a bar's or a column's track at bar_pitch_px. The count divides the track evenly from its start, so a pitch is length / count."

STYLES = [
 dict(style_id='rounded_ring', name='Rounded ring', mode='fill', caps='round', track_w=0.086, ind_w=0.086, dual_w=0.064, plot='fill', band='blend',
      intent='Thick round-capped rings in flat colour; reads like a fitness watch and needs only arcs, lines and triangles.',
      essential=['Round caps on every arc and bar end, track and indicator alike.', 'Ring thickness 0.086 of the widget size on dial, 0.064 on dual.', 'Flat colour: no gradient, glow or shadow.'],
      changed=['soft_slate and ice lost their background gradients.', 'infograph lost its fine tick scale and slimmer ring, because geometry is fixed per style.', 'activity_rings lost its per-ring tinted tracks: there is one track colour per palette.'],
      palettes=[P('activity_rings', 'dark', 'nunito_800', 1.0, ['#000000', '#FFFFFF', '#FA114F', '#A0A0A6', '#FFD60A', '#370411', '#A6FF00']),
                P('soft_slate', 'dark', 'outfit_500', 1.0, ['#1D242D', '#EAF0F6', '#7CC4FF', '#9AA9BA', '#FF6B6B', '#3B4756', '#FFB4A2']),
                P('infograph', 'dark', 'inter_600', 0.95, ['#000000', '#FFFFFF', '#FF9F0A', '#A6A6A6', '#FF375F', '#222222', '#30D5C8']),
                P('ice', 'light', 'manrope_700', 0.95, ['#FFFFFF', '#0F2540', '#0A84FF', '#566B82', '#E0245E', '#D2DCE7', '#0F2540'])]),
 dict(style_id='needle_dial', name='Needle dial', mode='fill', caps='butt', dial='needle', track_w=0.055, ind_w=0.055, dual_w=0.055, plot='line', band='solid', thin_bars=True,
      intent='A printed tick scale with numerals and a tapered needle; the classic pod gauge, and the best style for reading rate of change.',
      essential=['The tapered needle and its hub.', 'The dial sweeps 240 degrees, not 270, so the end numerals clear the value. Four numerals on that sweep, three on the 180 degree sweep.', 'The value sits below the hub, so the needle never crosses it.', 'The label sits above the hub, centred between it and the top numerals, clear of both.'],
      changed=['The bezel ring on chronograph and white_face_tuner is dropped.', 'Every palette now draws the thin value arc.', 'The ticks are 4 px (minor) and 8 px (major) wide, not 3 and 7, and about 2 px longer, to be seen on the 1.43 inch panel.', 'The numerals are in the palette\'s value face, about 40 px at full size, not 34 px Montserrat: the label font has no larger step, and the face gives each palette\'s scale its character.', 'motorsport_classic and white_face_tuner use the same red for accent and warning: the warning state shows in the value text and the edge band, not in the needle.'],
      palettes=[P('motorsport_classic', 'dark', 'barlow_condensed_600', 1.0, ['#000000', '#F5F5F5', '#E5231B', '#9A9A9A', '#E5231B', '#2A2A2A', '#FFB300']),
                P('flieger', 'dark', 'oswald_500', 1.0, ['#000000', '#F2EDE0', '#F2EDE0', '#A39E92', '#D7332A', '#333333', '#E3A008']),
                P('chronograph', 'light', 'jost_500', 1.0, ['#EFE8D8', '#1B1B1B', '#D9480F', '#5F5A4E', '#B3261E', '#CFC7B2', '#1F4E79']),
                P('white_face_tuner', 'light', 'russo_one_400', 0.8, ['#F2F2F2', '#111111', '#E10600', '#505050', '#E10600', '#CFCFCF', '#111111'])]),
 dict(style_id='glow_arc', name='Glow arc', mode='fill', caps='round', track_w=0.06, ind_w=0.06, dual_w=0.055, plot='fill', band='blend',
      glow=[dict(part='glow_outer', width_add_ratio=0.040, opacity=0.18), dict(part='glow_inner', width_add_ratio=0.020, opacity=0.35)],
      intent='A round-capped arc with a soft glow, for a neon look after dark.',
      essential=['The two glow layers behind the indicator of dial, dual and bar.', 'Round caps.', 'A wide display typeface for the value.'],
      changed=['The glow is two wider arcs in fixed blended colours, not a blur.', 'The ring sits 0.04 of the size further in than the other styles\' rings, so its outer glow ends where theirs do, inside the safe circle.', 'neon_grid and synthwave lost their background gradients; neon_grid is true black.', 'synthwave: warning is now gold and accent2 is cyan, so warning differs from the pink accent.'],
      palettes=[P('neon_grid', 'dark', 'orbitron_600', 0.72, ['#000000', '#E8FBFF', '#00E5FF', '#6FA0B5', '#FF3D6E', '#10293A', '#FF3DCB']),
                P('synthwave', 'dark', 'audiowide_400', 0.74, ['#1A0A33', '#FFE9FB', '#FF4FD8', '#BE97DE', '#FFC857', '#3D1D66', '#7DF9FF'])]),
 dict(style_id='flat_block', name='Flat block', mode='fill', caps='butt', track_w=0.073, ind_w=0.073, dual_w=0.064, plot='steps', band='blend',
      intent='Square-cut solid arcs in flat colour with poster type; high contrast in daylight.',
      essential=['Square (butt) ends on every arc and bar.', 'The stepped plot line on strip.', 'Flat colour.'],
      changed=['night_block is new: the dark default palette the style lacked.', 'heritage_livery lost its background gradient.', 'e_paper no longer draws a fine tick scale.'],
      palettes=[P('night_block', 'dark', 'bebas_neue_400', 1.15, ['#000000', '#F2F2F2', '#FF6A13', '#9A9A9A', '#FF2D2D', '#262626', '#6FB7E9']),
                P('e_paper', 'light', 'space_grotesk_600', 1.0, ['#F7F7F5', '#111111', '#111111', '#5A5A5A', '#C1272D', '#D6D6D2', '#6B6B6B']),
                P('heritage_livery', 'light', 'bebas_neue_400', 1.15, ['#8FC1E3', '#0B2545', '#FF6A13', '#27425F', '#C8102E', '#6FA3C9', '#0B2545'])]),
 dict(style_id='led_segments', name='LED segments', mode='segments', caps='butt', track_w=0.073, ind_w=0.073, dual_w=0.064, plot='bars', band='blend',
      segments=dict(gap_px=4, arc_pitch_px=18, bar_pitch_px=12, count_rule=COUNT_RULE),
      intent='Rows of discrete blocks that light up; built to be read at a glance.',
      essential=['Segments at an 18 px pitch along the arc, 54 over a full-face dial\'s 270 degrees, with a 4 px gap; the count follows the arc\'s length.', 'The indicator ends on a segment edge: the value is rounded to the nearest segment.', 'Bars and columns use the same blocks: a 12 px pitch with a 4 px gap.'],
      changed=['rally_led has the style\'s pitch, not its own 27 segments: segments are counted from the arc\'s length, so every palette and every size has the same segment and gap.', 'The gaps are 4 px, not 3, and a bar or column has as many blocks as its length holds at 12 px (16 on the vertical bar, not 26), to be seen on the 1.43 inch panel.', 'carbon_race is upright: Saira Condensed has no italic.', 'lcd_retro is single-hue, so its warning state inverts the value.'],
      palettes=[P('rally_led', 'dark', 'teko_600', 1.2, ['#000000', '#FFFFFF', '#39FF5A', '#9A9A9A', '#FF2D2D', '#1E1E1E', '#FFD60A']),
                P('carbon_race', 'dark', 'saira_condensed_700', 1.1, ['#000000', '#FFFFFF', '#FFE600', '#959BA1', '#FF3B30', '#262A2E', '#00B2FF']),
                P('lcd_retro', 'light', 'share_tech_mono_400', 0.9, ['#A9B59A', '#1E2A1C', '#1E2A1C', '#33402F', '#1E2A1C', '#97A389', '#33402F'])]),
 dict(style_id='tick_scale', name='Tick scale', mode='ticks', caps='butt', track_w=0.073, ind_w=0.073, dual_w=0.064, plot='line', band='blend',
      ticks=dict(width_px=5, arc_pitch_px=10, bar_pitch_px=8, count_rule=COUNT_RULE),
      intent='The arc is a dense fan of radial ticks in one hue; ticks up to the value are lit.',
      essential=['Ticks 5 px wide at a 10 px pitch along the arc, 97 over a full-face dial\'s 270 degrees; 5 px with 3 px gaps along a bar or column. The count follows the length.', 'Unlit ticks stay visible in the track colour.', 'One hue per palette.'],
      changed=['Both palettes are true black.', 'The ticks are 5 px with gaps of 3 px or more, not 135 ticks of 3 px with 3.5 px gaps over 270 degrees (and 0.2 px on the vertical bar), to be seen on the 1.43 inch panel.', 'accent2 differs from accent only in lightness, so dual and the xy reference run are weak in this style.'],
      palettes=[P('amber_night', 'dark', 'saira_condensed_600', 1.1, ['#000000', '#FF9A1F', '#FF9A1F', '#B5661A', '#FF3B1F', '#2E1C0B', '#FFD08A']),
                P('hud', 'dark', 'chakra_petch_600', 0.95, ['#000000', '#59FF7A', '#59FF7A', '#35A852', '#FFB000', '#0F3317', '#B8FFC6'])]),
 dict(style_id='fine_line', name='Fine line', mode='fill', caps='round', track_w=0.013, ind_w=0.039, dual_w=0.039, plot='line', band='solid', thin_bars=True,
      intent='A slim arc on a hairline track with light type; as little ink as possible.',
      essential=['The track is a hairline, 0.013 of the widget size; the indicator is three times as wide.', 'Light-weight value type.'],
      changed=['The indicator grew from 6 px to 18 px at full size, to be visible on the 1.43 inch panel.', 'blueprint lost its background gradient and its tick scale.', 'Minimum widget sizes are 1.25 times those of the other styles. Which parts show at a size is the same as in the other styles, so a full-face dial keeps its label, unit and peak line.'],
      palettes=[P('stealth', 'dark', 'inter_300', 1.0, ['#000000', '#E0E0E0', '#FFFFFF', '#8A8A8A', '#FF453A', '#2A2A2A', '#8F8F8F']),
                P('blueprint', 'dark', 'jetbrains_mono_500', 0.76, ['#0B3A8C', '#FFFFFF', '#FFFFFF', '#B4CCF2', '#FFAB8F', '#3D6CC4', '#FFD34D'])]),
]
ST = STYLES[0]

def glow_reach(st):
    """How far, as a ratio of S, the widest glow layer reaches past the ring's edge; 0 without glow."""
    return max([L['width_add_ratio'] for L in st.get('glow', [])] or [0])
def geometry(st):
    # Rings sit 10 px from the panel's edge at full size; a glowing ring sits further in by its glow, so the glow ends there.
    inset = round(0.0215 + glow_reach(st), 4)
    g = {
     'dial': dict(inset_ratio=inset, track_width_ratio=st['track_w'], indicator_width_ratio=st['ind_w'], end_caps=st['caps'], indicator_mode=st['mode'],
                  variants={'0': dict(sweep_start_deg=135, sweep_end_deg=45, label_cy=0.27, value_cy=0.515, unit_cy=0.70, secondary_cy=0.80),
                            '1': dict(sweep_start_deg=180, sweep_end_deg=0, label_cy=0.36, value_cy=0.575, unit_cy=0.745, secondary_cy=0.84)},
                  value_h_ratio=0.31, label_h_ratio=0.062, secondary_h_ratio=0.075,
                  zero_mark=dict(outer_ratio=0.006, inner_ratio=0.030, width_px=5), peak_marker=dict(gap_ratio=0.011, height_ratio=0.047, half_width_ratio=0.028),
                  target_marker=dict(width_px=6, overshoot_ratio=0.008), over_range_chevron=dict(offset_deg=7, half_width_ratio=0.03),
                  edge_band=dict(outer_inset_ratio=0.004, width_ratio=0.015), unavailable_mark=dict(half_span_ratio=0.25, width_ratio=0.013)),
     'number': dict(label_h_of_height=0.17, value_h_of_height=0.50, value_width_fill=0.92, glyph_advance=0.60, label_by=0.25, value_cy=0.52, unit_by=0.74, secondary_by=0.86,
                    unit_min_height_px=300, secondary_min_height_px=380, level_bar=dict(cy=0.84, width_of_width=0.66, thickness_of_height=0.065, min_thickness_px=8)),
     'bar': dict(text_by=0.42, bar_cy=0.74, thickness_of_height=(0.16 if st.get('thin_bars') else 0.30), track_thickness_px=(5 if st.get('thin_bars') else None), max_thickness_px=34,
                 label_h_of_height=0.28, value_h_of_height=0.46, end_caps=st['caps'], origin_mark=dict(overshoot_px=8, width_px=5), target_marker=dict(height_of_thickness=0.6),
                 vertical=dict(bar_top=0.20, bar_bottom=0.84, thickness_of_width=(0.18 if st.get('thin_bars') else 0.34), value_by=0.12, label_by=0.97)),
     'lamp': dict(disc_r_of_height=0.32, disc_cx_of_height=0.5, label_x_of_height=0.98, label_h_of_height=0.30),
     'dual': dict(inset_ratio=inset, track_width_ratio=min(st['track_w'], st['dual_w']), indicator_width_ratio=st['dual_w'], gap_ratio=0.013, end_caps=st['caps'],
                  label0_cy=0.305, value0_cy=0.42, divider_cy=0.53, value1_cy=0.64, label1_cy=0.765, value_h_ratio=0.19, label_h_ratio=0.062, dot_r_ratio=0.019),
     'columns': dict(area=dict(x0=0.17, x1=0.83, y0=0.34, y1=0.68), column_fill_of_pitch=(0.36 if st.get('thin_bars') else 0.68), track_width_px=(6 if st.get('thin_bars') else None),
                     header_by=0.265, label_x=0.17, value_x=0.83, value_h_of_height=0.18, numbers_by=0.762, secondary_by=0.832, marker=dict(height_ratio=0.043, half_width_ratio=0.026)),
     'gforce': dict(cy_ratio=0.448, g_radius_ratio=0.24, rings_g=[0.5, 1.0, 1.5], ring_width_px=3.5, dot_r_ratio=0.045, halo_r_ratio=0.066,
                    trail=dict(samples=8, width_min_px=4, width_max_px=11), envelope=dict(directions=12, width_px=3.5, dash_px=[8, 7]), value_cy=0.86, value_h_ratio=0.115),
     'strip': dict(label_by=0.14, value_cy=0.275, value_h_of_height=0.20, plot=dict(x0=0.12, x1=0.90, y0=0.42, y1=0.74), plot_mode=st['plot'],
                   line_width_ratio=0.013, end_dot_r_ratio=0.026, secondary_by=0.82, samples=60, fill_opacity=0.25),
     'xy': dict(label_by=0.14, value_cy=0.275, value_h_of_height=0.20, plot=dict(x0=0.16, x1=0.86, y0=0.40, y1=0.735),
                line_width_ratio=0.013, reference_width_px=4, reference_dash_px=[9, 8], dot_r_ratio=0.028, axis_labels_by=0.80, bins=51),
    }
    if st.get('segments'): g['dial']['segments'] = st['segments']
    if st.get('ticks'): g['dial']['tick_fill'] = st['ticks']
    if st.get('glow'): g['dial']['glow_layers'] = st['glow']
    if st.get('dial') == 'needle':
        g['dial'].update(indicator_mode='needle', needle=dict(tip_inset_ratio=0.082, base_half_width_ratio=0.019, tip_half_width_ratio=0.0086, tail_ratio=0.08, hub_r_ratio=0.052, hub_dot_r_ratio=0.017),
                         ticks=dict(major_count_variant_0=7, major_count_variant_1=5, minor_per_major=4, major_length_ratio=0.077, major_width_px=8, minor_length_ratio=0.038, minor_width_px=4,
                                    numerals_variant_0=4, numerals_variant_1=3, numeral_r_inset_ratio=0.135, numeral_h_ratio=0.086),
                         scale_arc=dict(r_inset_ratio=0.015, width_ratio=0.03), peak_marker=dict(gap_ratio=0.078, height_ratio=0.047, half_width_ratio=0.028))
        g['dial']['variants'] = {'0': dict(sweep_start_deg=150, sweep_end_deg=30, value_cy=0.745, label_cy=0.34), '1': dict(sweep_start_deg=180, sweep_end_deg=0, value_cy=0.70, label_cy=0.32)}
        g['dial']['value_h_ratio'] = 0.185; g['dial']['unit'] = 'after the value, baseline-aligned, 8 px gap, label font'
    return g
G = geometry(ST)

def keep_clear_top(kind, variant=0):
    """Where a dial's or dual's open bottom starts, as a ratio of S. Below it, between 0.30 and 0.70 of S, the kind draws
    nothing in any state or size: the 270 degree sweep (240 on needle_dial) and the 180 degree one leave the bottom open,
    and the lowest text there is the dial's secondary line (0.842), needle_dial's value and unit (0.81; its label is above
    the hub), the semicircle's secondary line (0.882) or dual's inner label (0.800). The warning edge_band, a full circle,
    is outside the content shape anyway."""
    if kind == 'dual': return 0.86
    if variant == 1: return 0.90
    return 0.86
def content_shapes(kind, variant=0, flags=()):
    """The outer edge of what a kind draws, as ratios of its bounds. Radial kinds: of S = min(w, h), centred.
    A dial's or dual's circle names its open bottom as keep_clear: the circle minus that rectangle is what it draws."""
    r = 0.5 - G['dial']['inset_ratio'] + glow_reach(ST)
    if kind in ('dial', 'dual'):
        top = keep_clear_top(kind, variant)
        return [dict(shape='circle', cx=0.5, cy=0.5, r=round(r, 4), of='S', keep_clear=dict(x=0.3, y=top, w=0.4, h=round(1 - top, 4)))]
    if kind == 'gforce':
        g = G['gforce']; return [dict(shape='circle', cx=0.5, cy=g['cy_ratio'], r=round(g['g_radius_ratio'] * 1.5, 4), of='S'), dict(shape='rect', x=0.36, y=round(g['value_cy'] - 0.05, 4), w=0.30, h=0.09, of='S')]
    if kind == 'number':
        o = [dict(shape='rect', x=0.2, y=0.17, w=0.6, h=0.62)]
        if 'show_level_bar' in flags: o.append(dict(shape='rect', x=0.17, y=0.79, w=0.66, h=0.10, when='show_level_bar'))
        elif 'show_peak' in flags: o.append(dict(shape='rect', x=0.33, y=0.80, w=0.34, h=0.09, when='show_peak and height >= 380'))
        return o
    if kind == 'bar': return [dict(shape='rect', x=0.2, y=0.0, w=0.6, h=1.0)] if variant == 1 else [dict(shape='rect', x=0.0, y=0.12, w=1.0, h=0.80)]
    if kind == 'lamp': return [dict(shape='rect', x=0.05, y=0.10, w=0.90, h=0.80)]
    if kind == 'columns': return [dict(shape='rect', x=0.17, y=0.16, w=0.66, h=0.12), dict(shape='rect', x=0.17, y=0.30, w=0.66, h=0.50), dict(shape='rect', x=0.33, y=0.80, w=0.34, h=0.07)]
    if kind == 'strip': return [dict(shape='rect', x=0.28, y=0.09, w=0.44, h=0.26), dict(shape='rect', x=0.12, y=0.40, w=0.78, h=0.36), dict(shape='rect', x=0.33, y=0.79, w=0.34, h=0.08)]
    if kind == 'xy': return [dict(shape='rect', x=0.28, y=0.09, w=0.44, h=0.26), dict(shape='rect', x=0.16, y=0.40, w=0.70, h=0.335), dict(shape='rect', x=0.16, y=0.755, w=0.70, h=0.05)]
def shape_extent(bounds, sh):
    """-> list of (x, y) points, or (cx, cy, r) for a circle, in panel pixels"""
    x, y, w, h = bounds
    if sh.get('of') == 'S':
        S = min(w, h); ox = x + (w - S) / 2.0; oy = y + (h - S) / 2.0
        if sh['shape'] == 'circle': return ('circle', ox + sh['cx'] * S, oy + sh['cy'] * S, sh['r'] * S)
        return ('rect', ox + sh['x'] * S, oy + sh['y'] * S, sh['w'] * S, sh['h'] * S)
    return ('rect', x + sh['x'] * w, y + sh['y'] * h, sh['w'] * w, sh['h'] * h)
def farthest(bounds, kind, variant=0, flags=()):
    """Largest distance from the panel centre to any point of the kind's content shape."""
    d = 0
    for sh in content_shapes(kind, variant, flags):
        e = shape_extent(bounds, sh)
        if e[0] == 'circle': d = max(d, math.hypot(e[1] - 233, e[2] - 233) + e[3])
        else: d = max([d] + [math.hypot(px - 233, py - 233) for px in (e[1], e[1] + e[3]) for py in (e[2], e[2] + e[4])])
    return d

OVERLAYS = dict(
    degraded_badge=dict(cx=233, cy=439, r=16, fill_role='warning', mark='!', mark_font_px=24, mark_role='background', zone=[215, 421, 36, 36],
                        rule='Drawn last, on top of everything. May appear on any layout.'),
    built_in_layout_notice=dict(text='BUILT-IN', cx=233, baseline_y=416, font_px=24, color_role='muted', zone=[165, 396, 136, 24],
                                rule='Appears only on the built-in layout.'))

def rgb(h): return tuple(int(h[i:i + 2], 16) for i in (1, 3, 5))
def hexc(t): return '#%02X%02X%02X' % tuple(int(round(v)) for v in t)
def blend(top, base, a):
    t, b = rgb(top), rgb(base); return hexc([t[i] * a + b[i] * (1 - a) for i in range(3)])
def rgb565(h):
    r, g, b = rgb(h); return '0x%04X' % (((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3))
def n(x): return ('%.1f' % x).rstrip('0').rstrip('.')
def nd(x):
    """An arc's ends and radius, and a dashed piece's numbers (its dash lengths, offset and geometry), to 1/10,000 px. To
    one decimal, an arc of exactly 180 degrees has ends that no circle of its radius joins, and SVG draws it off its circle;
    and a pattern's period would be off the segment or tick pitch and each piece would start off its place, so the track's,
    a band's and the indicator's patterns would drift apart along a sweep."""
    return ('%.4f' % x).rstrip('0').rstrip('.')
def pick(steps, target):
    ok = [s for s in steps if s <= target]; return max(ok) if ok else min(steps)
def fmt(v, dec): return ('%.' + str(dec) + 'f') % v
def clamp(v, a=0.0, b=1.0): return max(a, min(b, v))

class C:
    """Drawing context: one palette of the current style."""
    def __init__(self, pal):
        self.pal = pal
        for k, v in zip(ROLES, pal['roles']): setattr(self, k, v)
        self.vfam, self.vw = FONTS[pal['font_id']][:2]; self.lfam, self.lw = FONTS[LABEL_FONT][:2]
        self.vs = pal['value_scale']; self.mono = self.warning == self.foreground
        self.band = blend(self.warning, self.track, 0.6) if ST['band'] == 'blend' else self.warning
        self.fill = blend(self.accent, self.background, G['strip']['fill_opacity'])
    def blends(self):
        b = {}
        if ST['band'] == 'blend': b['warning_band'] = dict(of='warning 60% over track', hex=self.band, rgb565=rgb565(self.band))
        if ST['plot'] == 'fill': b['plot_fill'] = dict(of='accent 25% over background', hex=self.fill, rgb565=rgb565(self.fill))
        for L in ST.get('glow', []):
            for role in ('accent', 'accent2', 'warning'):
                col = blend(getattr(self, role), self.background, L['opacity'])
                b['%s_%s' % (L['part'], role)] = dict(of='%s %d%% over background' % (role, round(L['opacity'] * 100)), hex=col, rgb565=rgb565(col))
        return b
    def tv(self, id, x, y, s, size, fill, anchor='middle'):
        return '<text id="%s" x="%s" y="%s" text-anchor="%s" font-family="%s" font-weight="%s" font-size="%s" fill="%s">%s</text>' % (id, n(x), n(y + size * 0.355), anchor, self.vfam, self.vw, size, fill, s)
    def tl(self, id, x, y, s, size, fill, anchor='middle'):
        return '<text id="%s" x="%s" y="%s" text-anchor="%s" font-family="%s" font-weight="%s" font-size="%s" fill="%s">%s</text>' % (id, n(x), n(y), anchor, self.lfam, self.lw, size, fill, s)
    def value(self, p, x, y, txt, size, st, warn, anchor='middle'):
        """Value text. Single-hue palettes invert it in the warning state."""
        if warn and self.mono:
            wd = len(txt) * size * 0.62 + 20; x0 = x - wd / 2 if anchor == 'middle' else (x - wd + 10 if anchor == 'end' else x - 10)
            return ['<rect id="%svalue_box" x="%s" y="%s" width="%s" height="%s" fill="%s"/>' % (p, n(x0), n(y - size * 0.47), n(wd), n(size * 0.94), self.foreground),
                    self.tv(p + 'value', x, y, txt, size, self.background, anchor)]
        return [self.tv(p + 'value', x, y, txt, size, self.muted if st == 'no_data' else (self.warning if warn else self.foreground), anchor)]

def pt(cx, cy, r, a):
    t = math.radians(a); return cx + r * math.cos(t), cy + r * math.sin(t)
def arc_path(id, cx, cy, r, a0, a1, color, w, cap, dash=None, off=0):
    x0, y0 = pt(cx, cy, r, a0); x1, y1 = pt(cx, cy, r, a1)
    d = ' stroke-dasharray="%s" stroke-dashoffset="%s"' % (dash, nd(off)) if dash else ''
    return '<path id="%s" d="M%s %sA%s %s 0 %d 1 %s %s" fill="none" stroke="%s" stroke-width="%s" stroke-linecap="%s"%s/>' % (id, nd(x0), nd(y0), nd(r), nd(r), 1 if a1 - a0 > 180 else 0, nd(x1), nd(y1), color, n(w), cap, d)
def arc(id, cx, cy, r, a0, a1, color, w, cap='round'):
    if a1 - a0 >= 359.99: return '<circle id="%s" cx="%s" cy="%s" r="%s" fill="none" stroke="%s" stroke-width="%s"/>' % (id, n(cx), n(cy), n(r), color, n(w))
    return arc_path(id, cx, cy, r, a0, a1, color, w, cap)
def pattern():
    """The style's segment or tick block, or None in the fill and needle modes."""
    return ST.get('segments') if ST['mode'] == 'segments' else ST.get('ticks') if ST['mode'] == 'ticks' else None
def nearest(x):
    """x >= 0 to the nearest whole number, a tie going up, and anything within 1/1000 below a tie counted as one. A value
    that lands on a tie (12.4 on a 10 to 18 scale is 13.5 segments of 6 degrees) lands a hair either side of it in the
    Gauge's float and in Python's or JavaScript's double; the margin sends all three the same way."""
    return int(math.floor(x + 0.501))
def count_along(length, pitch):
    """D-106's size rule: how many segments or ticks a track of `length` px holds at `pitch`, at least one. The count, not
    a fixed number per style, so a smaller widget keeps the same segment and gap."""
    return max(1, nearest(length / float(pitch)))
def arc_step(R, sweep):
    """The degrees one segment or tick spans on an arc of radius R over `sweep` degrees; None in the fill and needle modes."""
    pa = pattern()
    return None if pa is None else sweep / float(count_along(math.radians(sweep) * R, pa['arc_pitch_px']))
def snap(a, base, step):
    return a if step is None else base + nearest((a - base) / step) * step
def ring(id, cx, cy, R, a0, a1, color, w, base, step):
    """One arc in the style's indicator mode. base = sweep start, for pattern alignment; step = arc_step() of the sweep."""
    if a1 - a0 < 0.05: return ''
    if step is not None:
        unit = math.radians(step) * R
        if ST['mode'] == 'segments': gap = ST['segments']['gap_px']; dash = '%s %s' % (nd(unit - gap), gap)
        else: tw = ST['ticks']['width_px']; dash = '%s %s' % (tw, nd(unit - tw))
        return arc_path(id, cx, cy, R, a0, a1, color, w, 'butt', dash, (math.radians(a0 - base) * R) % unit)
    return arc_path(id, cx, cy, R, a0, a1, color, w, ST['caps'])
def seg_line(id, x0, y0, x1, y1, color, w, tx0, ty0, tlen):
    """A straight bar piece in the style's mode. (tx0, ty0) = track start, tlen = track length, for alignment."""
    L = math.hypot(x1 - x0, y1 - y0)
    if L < 0.05: return ''
    pa = pattern()
    if pa is not None:
        unit = tlen / float(count_along(tlen, pa['bar_pitch_px']))
        dash = '%s %s' % (nd(unit - pa['gap_px']), pa['gap_px']) if ST['mode'] == 'segments' else '%s %s' % (pa['width_px'], nd(unit - pa['width_px']))
        off = math.hypot(x0 - tx0, y0 - ty0) % unit
        return '<line id="%s" x1="%s" y1="%s" x2="%s" y2="%s" stroke="%s" stroke-width="%s" stroke-dasharray="%s" stroke-dashoffset="%s"/>' % (id, nd(x0), nd(y0), nd(x1), nd(y1), color, n(w), dash, nd(off))
    return '<line id="%s" x1="%s" y1="%s" x2="%s" y2="%s" stroke="%s" stroke-width="%s" stroke-linecap="%s"/>' % (id, n(x0), n(y0), n(x1), n(y1), color, n(w), ST['caps'])
def snapf(f, tlen):
    """A fraction rounded to whole blocks or ticks of a track tlen long."""
    pa = pattern()
    if pa is not None:
        cnt = count_along(tlen, pa['bar_pitch_px']); return nearest(f * cnt) / float(cnt)
    return f
def tri(id, cx, cy, a, r_tip, r_base, hw, color):
    tx, ty = pt(cx, cy, r_tip, a); bx, by = pt(cx, cy, r_base, a)
    px, py = math.cos(math.radians(a + 90)) * hw, math.sin(math.radians(a + 90)) * hw
    return '<polygon id="%s" points="%s,%s %s,%s %s,%s" fill="%s"/>' % (id, n(tx), n(ty), n(bx + px), n(by + py), n(bx - px), n(by - py), color)
def line(id, x0, y0, x1, y1, color, w, cap='butt', dash=None):
    d = ' stroke-dasharray="%s"' % ' '.join(str(v) for v in dash) if dash else ''
    return '<line id="%s" x1="%s" y1="%s" x2="%s" y2="%s" stroke="%s" stroke-width="%s" stroke-linecap="%s"%s/>' % (id, n(x0), n(y0), n(x1), n(y1), color, n(w), cap, d)
def slash(c, id, cx, cy, S):
    g = G['dial']['unavailable_mark']; d = g['half_span_ratio'] * S
    return line(id, cx - d, cy + d, cx + d, cy - d, c.muted, max(3, g['width_ratio'] * S), 'round')
def shows(kind, part, w, h):
    """Whether the style's size_steps show `part` of `kind` at bounds w x h: the first step the widget reaches, or the
    smallest step below them all."""
    steps = size_steps(kind)
    for k in steps:
        if (h if 'min_height_px' in k else min(w, h)) >= k.get('min_height_px', k.get('min_bounds_px')): return part in k['show']
    return part in steps[-1]['show']
def cstate(ch, v):
    f = (v - ch['min']) / float(ch['max'] - ch['min'])
    warn = ('warn_hi' in ch and v > ch['warn_hi']) or ('warn_lo' in ch and v < ch['warn_lo'])
    return clamp(f), warn, (1 if f > 1 else -1 if f < 0 else 0)
def origin_of(ch, allow=True):
    if allow and 'origin' in ch: return ch['origin']
    return 0 if ch['min'] < 0 < ch['max'] else ch['min']
def edge_band(c, cx, cy, S, p=''):
    g = G['dial']['edge_band']
    return '<circle id="%sedge_band" cx="%s" cy="%s" r="%s" fill="none" stroke="%s" stroke-width="%s"/>' % (p, n(cx), n(cy), n(S / 2 - g['outer_inset_ratio'] * S - g['width_ratio'] * S / 2), c.warning, n(g['width_ratio'] * S))
def glow_arcs(c, p, cx, cy, R, a0, a1, w, role, S):
    o = []
    for L in ST.get('glow', []):
        if a1 - a0 > 0.3: o.append(arc_path(p + L['part'], cx, cy, R, a0, a1, blend(getattr(c, role), c.background, L['opacity']), w + 2 * L['width_add_ratio'] * S, 'round'))
    return o

FV = ('show_value', 'show_label')

def dial_needle(c, box, ch, v, st, variant, flags, peak, p):
    x, y, w, h = box; S = min(w, h); cx, cy = x + w / 2.0, y + h / 2.0; g = G['dial']; V = g['variants'][str(variant)]; T = g['ticks']; N = g['needle']
    Ro = S / 2.0 - g['inset_ratio'] * S; a0 = V['sweep_start_deg']; a1 = V['sweep_end_deg'] + 360; ang = lambda f: a0 + f * (a1 - a0)
    fr = lambda val: clamp((val - ch['min']) / float(ch['max'] - ch['min'])); top = y + (h - S) / 2; o = []
    ls = pick(LSTEPS, g['label_h_ratio'] * S); ly = top + V['label_cy'] * S + ls * 0.36
    if st == 'unavailable':
        o.append(slash(c, p + 'unavailable_mark', cx, cy, S))
        if 'show_label' in flags and shows('dial', 'label', w, h): o.append(c.tl(p + 'label', cx, ly, ch['label'], ls, c.muted))
        return o
    nmaj = T['major_count_variant_0'] if variant == 0 else T['major_count_variant_1']; per = T['minor_per_major'] + 1; total = (nmaj - 1) * per
    mj = []; mn = []
    for i in range(total + 1):
        a = a0 + (a1 - a0) * i / float(total); major = i % per == 0
        ln = (T['major_length_ratio'] if major else T['minor_length_ratio']) * S; ax, ay = pt(cx, cy, Ro, a); bx, by = pt(cx, cy, Ro - ln, a)
        (mj if major else mn).append('<line x1="%s" y1="%s" x2="%s" y2="%s"/>' % (n(ax), n(ay), n(bx), n(by)))
    o.append('<g id="%sticks_minor" stroke="%s" stroke-width="%s">%s</g>' % (p, c.muted, T['minor_width_px'], ''.join(mn)))
    o.append('<g id="%sticks_major" stroke="%s" stroke-width="%s">%s</g>' % (p, c.foreground, T['major_width_px'], ''.join(mj)))
    sa = g['scale_arc']; Rs = Ro - sa['r_inset_ratio'] * S; sw = sa['width_ratio'] * S
    if 'warn_hi' in ch: o.append(arc_path(p + 'warning_band_hi', cx, cy, Rs, ang(fr(ch['warn_hi'])), a1, c.band, sw, 'butt'))
    if 'warn_lo' in ch: o.append(arc_path(p + 'warning_band_lo', cx, cy, Rs, a0, ang(fr(ch['warn_lo'])), c.band, sw, 'butt'))
    if shows('dial', 'tick_labels', w, h):
        # The numerals are value text: the palette's face at a numeral step, centred on their place.
        nn = T['numerals_variant_0'] if variant == 0 else T['numerals_variant_1']; ns = pick(NSTEPS, T['numeral_h_ratio'] * S * c.vs); big = max(abs(ch['min']), abs(ch['max'])) >= 1000
        nums = []
        for i in range(nn):
            f = i / float(nn - 1); val = ch['min'] + f * (ch['max'] - ch['min']); nx, ny = pt(cx, cy, Ro - T['numeral_r_inset_ratio'] * S, ang(f))
            nums.append('<text x="%s" y="%s">%s</text>' % (n(nx), n(ny + ns * 0.355), fmt(val / 1000.0, 0) if big else fmt(val, 0)))
        o.append('<g id="%stick_labels" text-anchor="middle" font-family="%s" font-weight="%s" font-size="%s" fill="%s">%s</g>' % (p, c.vfam, c.vw, ns, c.foreground, ''.join(nums)))
    hub = ['<circle id="%shub" cx="%s" cy="%s" r="%s" fill="%s"/>' % (p, n(cx), n(cy), n(N['hub_r_ratio'] * S), c.foreground),
           '<circle id="%shub_dot" cx="%s" cy="%s" r="%s" fill="%s"/>' % (p, n(cx), n(cy), n(N['hub_dot_r_ratio'] * S), c.background)]
    if st == 'blocked': return o + hub
    warn = False; txt = '---'
    if 'target' in ch: o.append(tri(p + 'target_marker', cx, cy, ang(fr(ch['target'])), Ro - (T['major_length_ratio'] + 0.045) * S, Ro - (T['major_length_ratio'] + 0.005) * S, 0.022 * S, c.accent2))
    if 'show_peak' in flags and peak is not None and shows('dial', 'peak_marker', w, h):
        k = g['peak_marker']; rt = Ro - k['gap_ratio'] * S; o.append(tri(p + 'peak_marker', cx, cy, ang(fr(peak)), rt, rt - k['height_ratio'] * S, k['half_width_ratio'] * S, c.accent2))
    if st == 'value':
        f, warn, over = cstate(ch, v); txt = fmt(v, ch['decimals']); col = c.warning if warn else c.accent; a = ang(f)
        fa, fb = sorted([ang(fr(origin_of(ch))), a])
        if fb - fa > 0.3: o.append(arc_path(p + 'value_arc', cx, cy, Rs, fa, fb, col, sw, 'butt'))
        rt = Ro - N['tip_inset_ratio'] * S; t1 = pt(cx, cy, rt, a); tb = pt(cx, cy, -N['tail_ratio'] * S, a)
        px, py = math.cos(math.radians(a + 90)), math.sin(math.radians(a + 90)); bh = N['base_half_width_ratio'] * S; th = N['tip_half_width_ratio'] * S
        o.append('<polygon id="%sneedle" points="%s,%s %s,%s %s,%s %s,%s" fill="%s"/>' % (p, n(tb[0] + px * bh), n(tb[1] + py * bh), n(tb[0] - px * bh), n(tb[1] - py * bh), n(t1[0] - px * th), n(t1[1] - py * th), n(t1[0] + px * th), n(t1[1] + py * th), col))
        if over:
            aa = a1 + 7 if over > 0 else a0 - 7; d = 4 if over > 0 else -4; tx, ty = pt(cx, cy, Ro - 0.04 * S, aa + d); bx, by = pt(cx, cy, Ro - 0.04 * S, aa - d)
            dx, dy = math.cos(math.radians(aa)) * 0.03 * S, math.sin(math.radians(aa)) * 0.03 * S
            o.append('<polygon id="%sover_range_chevron" points="%s,%s %s,%s %s,%s" fill="%s"/>' % (p, n(tx), n(ty), n(bx + dx), n(by + dy), n(bx - dx), n(by - dy), c.foreground))
    o += hub
    if warn: o.append(edge_band(c, cx, cy, S, p))
    if 'show_value' in flags:
        vsz = pick(VSTEPS, g['value_h_ratio'] * S * c.vs); vy = top + V['value_cy'] * S; o += c.value(p, cx, vy, txt, vsz, st, warn)
        if shows('dial', 'unit', w, h) and st == 'value': o.append(c.tl(p + 'unit', cx + len(txt) * vsz * 0.27 + 8, vy + vsz * 0.355, ch.get('unit_text', ''), 24, c.muted, 'start'))
    if 'show_label' in flags and shows('dial', 'label', w, h): o.append(c.tl(p + 'label', cx, ly, ch['label'], ls, c.muted))
    return o

def dial(c, box, ch, v=None, st='value', variant=0, flags=FV, peak=None, p=''):
    if ST.get('dial') == 'needle': return dial_needle(c, box, ch, v, st, variant, flags, peak, p)
    x, y, w, h = box; S = min(w, h); cx, cy = x + w / 2.0, y + h / 2.0; g = G['dial']; V = g['variants'][str(variant)]
    tw = g['track_width_ratio'] * S; iw = g['indicator_width_ratio'] * S; R = S / 2.0 - g['inset_ratio'] * S - max(tw, iw) / 2
    a0 = V['sweep_start_deg']; a1 = V['sweep_end_deg'] + 360; ang = lambda f: a0 + f * (a1 - a0)
    fr = lambda val: clamp((val - ch['min']) / float(ch['max'] - ch['min'])); top = y + (h - S) / 2; o = []
    ls = pick(LSTEPS, g['label_h_ratio'] * S)
    if st == 'unavailable':
        o.append(slash(c, p + 'unavailable_mark', cx, cy, S))
        if 'show_label' in flags and shows('dial', 'label', w, h): o.append(c.tl(p + 'label', cx, top + V['label_cy'] * S + ls * 0.36, ch['label'], ls, c.muted))
        return o
    warn = False; ind = []; glow = []; stp = arc_step(R, a1 - a0)
    if st == 'value':
        f, warn, over = cstate(ch, v); col = c.warning if warn else c.accent
        fa, fb = sorted([snap(ang(fr(origin_of(ch))), a0, stp), snap(ang(f), a0, stp)])
        glow = glow_arcs(c, p, cx, cy, R, fa, fb, iw, 'warning' if warn else 'accent', S)
        if fb - fa > 0.3: ind.append(ring(p + 'indicator', cx, cy, R, fa, fb, col, iw, a0, stp))
        elif stp is None:
            ix, iy = pt(cx, cy, R, fa); ind.append('<circle id="%sindicator" cx="%s" cy="%s" r="%s" fill="%s"/>' % (p, n(ix), n(iy), n(iw / 2), col))
        if over:
            k = g['over_range_chevron']; a = a1 + k['offset_deg'] if over > 0 else a0 - k['offset_deg']; d = 4 if over > 0 else -4
            tx, ty = pt(cx, cy, R, a + d); bx, by = pt(cx, cy, R, a - d); dx, dy = math.cos(math.radians(a)) * k['half_width_ratio'] * S, math.sin(math.radians(a)) * k['half_width_ratio'] * S
            ind.append('<polygon id="%sover_range_chevron" points="%s,%s %s,%s %s,%s" fill="%s"/>' % (p, n(tx), n(ty), n(bx + dx), n(by + dy), n(bx - dx), n(by - dy), c.foreground))
    o += glow
    o.append(ring(p + 'track', cx, cy, R, a0, a1, c.track, tw, a0, stp))
    if 'warn_hi' in ch: o.append(ring(p + 'warning_band_hi', cx, cy, R, snap(ang(fr(ch['warn_hi'])), a0, stp), a1, c.band, tw, a0, stp))
    if 'warn_lo' in ch: o.append(ring(p + 'warning_band_lo', cx, cy, R, a0, snap(ang(fr(ch['warn_lo'])), a0, stp), c.band, tw, a0, stp))
    if st == 'blocked': return o
    o += ind; wm = max(tw, iw)
    og = origin_of(ch)
    if og > ch['min']:
        z = g['zero_mark']; ax, ay = pt(cx, cy, R + wm / 2 + z['outer_ratio'] * S, ang(fr(og))); bx, by = pt(cx, cy, R - wm / 2 - z['inner_ratio'] * S, ang(fr(og)))
        o.append(line(p + 'zero_mark', ax, ay, bx, by, c.foreground, z['width_px']))
    if 'target' in ch:
        t = g['target_marker']; ax, ay = pt(cx, cy, R + wm / 2 + t['overshoot_ratio'] * S, ang(fr(ch['target']))); bx, by = pt(cx, cy, R - wm / 2 - t['overshoot_ratio'] * S, ang(fr(ch['target'])))
        o.append(line(p + 'target_marker', ax, ay, bx, by, c.accent2, t['width_px']))
    if 'show_peak' in flags and peak is not None and shows('dial', 'peak_marker', w, h):
        k = g['peak_marker']; rt = R - wm / 2 - k['gap_ratio'] * S
        o.append(tri(p + 'peak_marker', cx, cy, ang(fr(peak)), rt, rt - k['height_ratio'] * S, k['half_width_ratio'] * S, c.accent2))
    if warn: o.append(edge_band(c, cx, cy, S, p))
    txt = '---' if st == 'no_data' else fmt(v, ch['decimals'])
    if 'show_value' in flags: o += c.value(p, cx, top + V['value_cy'] * S, txt, pick(VSTEPS, g['value_h_ratio'] * S * c.vs), st, warn)
    if 'show_label' in flags and shows('dial', 'label', w, h): o.append(c.tl(p + 'label', cx, top + V['label_cy'] * S + ls * 0.36, ch['label'], ls, c.muted))
    if 'show_value' in flags:
        if shows('dial', 'unit', w, h): o.append(c.tl(p + 'unit', cx, top + V['unit_cy'] * S + ls * 0.36, ch.get('unit_text', ''), ls, c.muted))
        if 'show_peak' in flags and peak is not None and shows('dial', 'secondary', w, h):
            ss = pick(LSTEPS, g['secondary_h_ratio'] * S); o.append(c.tl(p + 'secondary', cx, top + V['secondary_cy'] * S + ss * 0.36, 'PK ' + fmt(peak, ch['decimals']), ss, c.foreground))
    return o

def hbar(c, id, x0, x1, y, th, color, tx0=None, tlen=None):
    ins = th / 2 if ST['caps'] == 'round' and ST['mode'] == 'fill' else 0
    a, b = x0 + ins, max(x0 + ins, x1 - ins)
    return seg_line(id, a, y, b, y, color, th, (x0 if tx0 is None else tx0) + ins, y, (tlen if tlen is not None else (x1 - x0)) - 2 * ins)

def number(c, box, ch, v=None, st='value', flags=FV, peak=None, p=''):
    x, y, w, h = box; g = G['number']; cx = x + w / 2.0; o = []; has_label = 'show_label' in flags
    ls = pick(LSTEPS, min(g['label_h_of_height'] * h, LSTEPS[0]))
    if st == 'unavailable':
        o.append(slash(c, p + 'unavailable_mark', cx, y + h / 2.0, min(w, h) * 0.8))
        if has_label: o.append(c.tl(p + 'label', cx, y + g['label_by'] * h, ch['label'], ls, c.muted))
        return o
    lb = g['level_bar']; bar_on = 'show_level_bar' in flags
    if bar_on:
        th = max(lb['min_thickness_px'], lb['thickness_of_height'] * h); bw = lb['width_of_width'] * w; by = y + lb['cy'] * h
        o.append(hbar(c, p + 'level_track', cx - bw / 2, cx + bw / 2, by, th, c.track))
    if st == 'blocked': return o
    warn = False; txt = '---'
    if st == 'value':
        f, warn, over = cstate(ch, v); txt = fmt(v, ch['decimals'])
        if bar_on: o.append(hbar(c, p + 'level_indicator', cx - bw / 2, cx - bw / 2 + max(th, bw * snapf(f, bw)), by, th, c.warning if warn else c.accent, cx - bw / 2, bw))
    widest = max(len(fmt(ch['max'], ch['decimals'])), len(fmt(ch['min'], ch['decimals'])))
    vsz = pick(VSTEPS, min(g['value_h_of_height'] * h, w * g['value_width_fill'] / (widest * g['glyph_advance'])) * c.vs)
    if 'show_value' in flags: o += c.value(p, cx, y + (g['value_cy'] if has_label else 0.5) * h, txt, vsz, st, warn)
    if has_label: o.append(c.tl(p + 'label', cx, y + g['label_by'] * h, ch['label'], ls, c.muted))
    if shows('number', 'unit', w, h): o.append(c.tl(p + 'unit', cx, y + g['unit_by'] * h + ls * 0.36, ch.get('unit_text', ''), ls, c.muted))
    if shows('number', 'secondary', w, h) and 'show_peak' in flags and peak is not None and not bar_on:
        o.append(c.tl(p + 'secondary', cx, y + g['secondary_by'] * h, 'PK ' + fmt(peak, ch['decimals']), LSTEPS[0], c.foreground))
    if warn:
        if min(w, h) < 380: o.append('<rect id="%sedge_band" x="%s" y="%s" width="%s" height="%s" rx="10" fill="none" stroke="%s" stroke-width="5"/>' % (p, n(x + 3), n(y + 3), n(w - 6), n(h - 6), c.warning))
        else: o.append(edge_band(c, cx, y + h / 2.0, min(w, h), p))
    return o

def bar(c, box, ch, v=None, st='value', variant=0, flags=FV, p=''):
    x, y, w, h = box; g = G['bar']; o = []
    fr = lambda val: clamp((val - ch['min']) / float(ch['max'] - ch['min'])); text = ('show_value' in flags) or ('show_label' in flags)
    rnd = ST['caps'] == 'round' and ST['mode'] == 'fill'
    if variant == 0:
        th = min(g['thickness_of_height'] * h, g['max_thickness_px']); tt = g['track_thickness_px'] or th; by = y + (g['bar_cy'] if text else 0.5) * h
        ls = pick(LSTEPS, g['label_h_of_height'] * h); vsz = pick(VSTEPS, g['value_h_of_height'] * h * c.vs); ty = y + g['text_by'] * h; ins = th / 2 if rnd else 0
        if st == 'unavailable':
            o.append(slash(c, p + 'unavailable_mark', x + w / 2.0, y + h / 2.0, min(w, h)))
            if 'show_label' in flags: o.append(c.tl(p + 'label', x + ins, ty, ch['label'], ls, c.muted, 'start'))
            return o
        tl = w - 2 * ins; xs = lambda val: x + ins + snapf(fr(val), tl) * tl
        ind = []; glow = []; warn = False; txt = '---'
        if st == 'value':
            f, warn, over = cstate(ch, v); txt = fmt(v, ch['decimals']); a, b = sorted([xs(origin_of(ch)), xs(v)])
            for L in ST.get('glow', []):
                if b - a > 0.3: glow.append(line(p + L['part'], a, by, b, by, blend(c.warning if warn else c.accent, c.background, L['opacity']), th + 2 * L['width_add_ratio'] * REF, 'round'))
            ind.append(seg_line(p + 'indicator', a, by, b, by, c.warning if warn else c.accent, th, x + ins, by, tl))
            if over:
                ex = x + w + 4 if over > 0 else x - 4; d = 12 if over > 0 else -12
                ind.append('<polygon id="%sover_range_chevron" points="%s,%s %s,%s %s,%s" fill="%s"/>' % (p, n(ex + d), n(by), n(ex), n(by - 10), n(ex), n(by + 10), c.foreground))
            if ST.get('thin_bars'): ind.append('<polygon id="%spointer" points="%s,%s %s,%s %s,%s" fill="%s"/>' % (p, n(xs(v)), n(by - th / 2 - 3), n(xs(v) - 9), n(by - th / 2 - 19), n(xs(v) + 9), n(by - th / 2 - 19), c.foreground))
        o += glow
        o.append(seg_line(p + 'track', x + ins, by, x + w - ins, by, c.track, tt, x + ins, by, tl))
        if 'warn_hi' in ch: o.append(seg_line(p + 'warning_band_hi', xs(ch['warn_hi']), by, x + w - ins, by, c.band, tt, x + ins, by, tl))
        if 'warn_lo' in ch: o.append(seg_line(p + 'warning_band_lo', x + ins, by, xs(ch['warn_lo']), by, c.band, tt, x + ins, by, tl))
        if st == 'blocked': return o
        o += ind; og = origin_of(ch)
        if og > ch['min']:
            m = g['origin_mark']; o.append(line(p + 'origin_mark', xs(og), by - th / 2 - m['overshoot_px'], xs(og), by + th / 2 + m['overshoot_px'], c.foreground, m['width_px']))
        if 'target' in ch:
            tx = xs(ch['target']); t0 = by + th / 2 + 5; hh = max(12, th * g['target_marker']['height_of_thickness'])
            o.append('<polygon id="%starget_marker" points="%s,%s %s,%s %s,%s" fill="%s"/>' % (p, n(tx), n(t0), n(tx - hh * 0.6), n(t0 + hh), n(tx + hh * 0.6), n(t0 + hh), c.accent2))
        if 'show_label' in flags: o.append(c.tl(p + 'label', x + ins, ty, ch['label'], ls, c.muted, 'start'))
        if 'show_value' in flags: o += c.value(p, x + w - ins, ty - vsz * 0.355, txt, vsz, st, warn, 'end')
        return o
    gv = g['vertical']; th = gv['thickness_of_width'] * w; tt = g['track_thickness_px'] or th; bx = x + w / 2.0; y0 = y + gv['bar_bottom'] * h; y1 = y + gv['bar_top'] * h
    ls = pick(LSTEPS, 0.3 * w); vsz = pick(VSTEPS, 0.5 * w); ins = th / 2 if rnd else 0; tl = y0 - y1 - 2 * ins
    if st == 'unavailable': return [slash(c, p + 'unavailable_mark', bx, y + h / 2.0, w), c.tl(p + 'label', bx, y + gv['label_by'] * h, ch['label'], ls, c.muted)]
    ys = lambda val: y0 - ins - snapf(fr(val), tl) * tl
    o.append(seg_line(p + 'track', bx, y0 - ins, bx, y1 + ins, c.track, tt, bx, y0 - ins, tl))
    if 'warn_hi' in ch: o.append(seg_line(p + 'warning_band_hi', bx, ys(ch['warn_hi']), bx, y1 + ins, c.band, tt, bx, y0 - ins, tl))
    if st == 'blocked': return o
    warn = False; txt = '---'
    if st == 'value':
        f, warn, over = cstate(ch, v); txt = fmt(v, ch['decimals']); a, b = sorted([ys(origin_of(ch)), ys(v)], reverse=True)
        o.append(seg_line(p + 'indicator', bx, a, bx, b, c.warning if warn else c.accent, th, bx, y0 - ins, tl))
    o += c.value(p, bx, y + gv['value_by'] * h - 6, txt, vsz, st, warn)
    o.append(c.tl(p + 'label', bx, y + gv['label_by'] * h, ch['label'], ls, c.muted))
    return o

def lamp(c, box, ch, v=None, st='value', flags=('show_label',), p=''):
    x, y, w, h = box; g = G['lamp']; r = g['disc_r_of_height'] * h; lab = 'show_label' in flags
    dx = x + g['disc_cx_of_height'] * h if lab else x + w / 2.0; dy = y + h / 2.0; ls = pick(LSTEPS, g['label_h_of_height'] * h); o = []
    if st == 'unavailable': o.append(line(p + 'unavailable_mark', dx - r, dy + r, dx + r, dy - r, c.muted, 4, 'round'))
    elif st == 'blocked': return ['<circle id="%sdisc" cx="%s" cy="%s" r="%s" fill="none" stroke="%s" stroke-width="3"/>' % (p, n(dx), n(dy), n(r - 1.5), c.track)]
    elif st == 'no_data':
        o.append('<circle id="%sdisc" cx="%s" cy="%s" r="%s" fill="none" stroke="%s" stroke-width="3"/>' % (p, n(dx), n(dy), n(r - 1.5), c.muted))
        o.append(line(p + 'no_data_mark', dx - r * 0.45, dy, dx + r * 0.45, dy, c.muted, 4, 'round'))
    else: o.append('<circle id="%sdisc" cx="%s" cy="%s" r="%s" fill="%s"/>' % (p, n(dx), n(dy), n(r), c.warning if v else c.track))
    if lab: o.append(c.tl(p + 'label', x + g['label_x_of_height'] * h, dy + ls * 0.36, ch['label'], ls, c.foreground if (st == 'value' and v) else c.muted, 'start'))
    return o

def dual(c, box, chs, vs=None, sts=('value', 'value'), flags=FV, p=''):
    x, y, w, h = box; S = min(w, h); cx, cy = x + w / 2.0, y + h / 2.0; g = G['dual']; top = y + (h - S) / 2
    tw = g['track_width_ratio'] * S; iw = g['indicator_width_ratio'] * S; wm = max(tw, iw); R1 = S / 2.0 - g['inset_ratio'] * S - wm / 2; R2 = R1 - wm - g['gap_ratio'] * S
    a0, a1 = 135, 405; ang = lambda f: a0 + f * (a1 - a0); under = []; mid = []; over_ = []; anywarn = False
    if all(s == 'unavailable' for s in sts): over_.append(slash(c, p + 'unavailable_mark', cx, cy, S))
    vsz = pick(VSTEPS, g['value_h_ratio'] * S * c.vs); ls = pick(LSTEPS, g['label_h_ratio'] * S)
    for i, (ch, R, role) in enumerate(((chs[0], R1, 'accent'), (chs[1], R2, 'accent2'))):
        st = sts[i]; q = p + ('outer_' if i == 0 else 'inner_'); stp = arc_step(R, a1 - a0); fr = lambda val, ch=ch: clamp((val - ch['min']) / float(ch['max'] - ch['min'])); col = getattr(c, role)
        if st != 'unavailable':
            mid.append(ring(q + 'track', cx, cy, R, a0, a1, c.track, tw, a0, stp))
            if 'warn_hi' in ch: mid.append(ring(q + 'warning_band_hi', cx, cy, R, snap(ang(fr(ch['warn_hi'])), a0, stp), a1, c.band, tw, a0, stp))
            if 'warn_lo' in ch: mid.append(ring(q + 'warning_band_lo', cx, cy, R, a0, snap(ang(fr(ch['warn_lo'])), a0, stp), c.band, tw, a0, stp))
        if st == 'blocked': continue
        warn = False; txt = '---'
        if st == 'value':
            f, warn, over = cstate(ch, vs[i]); txt = fmt(vs[i], ch['decimals']); anywarn = anywarn or warn
            fa, fb = sorted([snap(ang(fr(origin_of(ch))), a0, stp), snap(ang(f), a0, stp)])
            under += glow_arcs(c, q, cx, cy, R, fa, fb, iw, 'warning' if warn else role, S)
            if fb - fa > 0.3: over_.append(ring(q + 'indicator', cx, cy, R, fa, fb, c.warning if warn else col, iw, a0, stp))
            elif stp is None:
                ix, iy = pt(cx, cy, R, fa); over_.append('<circle id="%sindicator" cx="%s" cy="%s" r="%s" fill="%s"/>' % (q, n(ix), n(iy), n(iw / 2), c.warning if warn else col))
        vy = top + (g['value0_cy'] if i == 0 else g['value1_cy']) * S; ly = top + (g['label0_cy'] if i == 0 else g['label1_cy']) * S
        if st == 'unavailable':
            if not all(s == 'unavailable' for s in sts): over_.append(line(q + 'unavailable_mark', cx - 0.07 * S, vy + 0.035 * S, cx + 0.07 * S, vy - 0.035 * S, c.muted, 5, 'round'))
        elif 'show_value' in flags: over_ += c.value(q, cx, vy, txt, vsz, st, warn)
        if 'show_label' in flags and shows('dual', 'label', w, h):
            tw_est = len(ch['label']) * ls * 0.68; r = g['dot_r_ratio'] * S; lx = cx - (tw_est + 3 * r) / 2
            over_.append('<circle id="%sdot" cx="%s" cy="%s" r="%s" fill="%s"/>' % (q, n(lx + r), n(ly), n(r), col))
            over_.append(c.tl(q + 'label', lx + 3 * r, ly + ls * 0.36, ch['label'], ls, c.muted, 'start'))
    if not any(s in ('blocked', 'unavailable') for s in sts) and 'show_value' in flags:
        over_.append(line(p + 'divider', cx - 0.16 * S, top + g['divider_cy'] * S, cx + 0.16 * S, top + g['divider_cy'] * S, c.track, 2.5))
    if anywarn: over_.append(edge_band(c, cx, cy, S, p))
    return under + mid + over_

def columns(c, box, chs, vs=None, sts=None, flags=FV, p=''):
    x, y, w, h = box; g = G['columns']; A = g['area']; nn = len(chs); sts = sts or ['value'] * nn; o = []
    ax0, ax1, ay0, ay1 = x + A['x0'] * w, x + A['x1'] * w, y + A['y0'] * h, y + A['y1'] * h
    pitch = (ax1 - ax0) / nn; cw = pitch * g['column_fill_of_pitch']; tw_ = g['track_width_px'] or cw; ch0 = chs[0]; ls = pick(LSTEPS, 0.062 * min(w, h))
    rnd = ST['caps'] == 'round' and ST['mode'] == 'fill'; ins = cw / 2 if rnd else 0; tl = ay1 - ay0 - 2 * ins
    fr = lambda val: clamp((val - ch0['min']) / float(ch0['max'] - ch0['min']))
    if all(s == 'unavailable' for s in sts):
        return [slash(c, p + 'unavailable_mark', x + w / 2.0, y + h / 2.0, min(w, h)), c.tl(p + 'label', x + w / 2.0, y + g['header_by'] * h, ch0['label'], ls, c.muted)]
    live = [i for i in range(nn) if sts[i] == 'value']; hi = max(live, key=lambda i: vs[i]) if live else None; anywarn = False
    for i in range(nn):
        cxm = ax0 + pitch * (i + 0.5); q = '%scol%d_' % (p, i + 1)
        if sts[i] != 'unavailable': o.append(seg_line(q + 'track', cxm, ay1 - ins, cxm, ay0 + ins, c.track, tw_, cxm, ay1 - ins, tl))
        else: o.append(line(q + 'unavailable_mark', cxm - cw * 0.4, ay1 - 0.06 * h, cxm + cw * 0.4, ay1 - 0.06 * h - cw * 0.8, c.muted, 4, 'round'))
        if sts[i] == 'blocked': continue
        if sts[i] == 'value':
            f, warn, over = cstate(ch0, vs[i]); anywarn = anywarn or warn; yt = ay1 - ins - snapf(f, tl) * tl
            o.append(seg_line(q + 'indicator', cxm, ay1 - ins, cxm, yt, c.warning if warn else c.accent, cw, cxm, ay1 - ins, tl))
            if i == hi:
                m = g['marker']; t0 = ay0 - 6
                o.append('<polygon id="%shighest_marker" points="%s,%s %s,%s %s,%s" fill="%s"/>' % (p, n(cxm), n(t0), n(cxm - m['half_width_ratio'] * w), n(t0 - m['height_ratio'] * h), n(cxm + m['half_width_ratio'] * w), n(t0 - m['height_ratio'] * h), c.foreground))
        o.append(c.tl(q + 'number', cxm, y + g['numbers_by'] * h + ls * 0.36, str(i + 1) if sts[i] == 'value' else '-', ls, c.foreground if i == hi else c.muted))
    for k in ('warn_hi', 'warn_lo'):
        if k in ch0:
            yw = ay1 - ins - fr(ch0[k]) * tl; o.append(line(p + 'warning_line_' + k[5:], ax0, yw, ax1, yw, c.band, 3, 'butt', [8, 7]))
    if all(s == 'blocked' for s in sts): return o
    vsz = pick(VSTEPS, g['value_h_of_height'] * h * c.vs)
    if 'show_label' in flags: o.append(c.tl(p + 'label', x + g['label_x'] * w, y + g['header_by'] * h, ch0['label'], ls, c.muted, 'start'))
    if 'show_value' in flags:
        txt = fmt(vs[hi], ch0['decimals']) if hi is not None else '---'; warnhi = hi is not None and cstate(ch0, vs[hi])[1]
        o += c.value(p, x + g['value_x'] * w, y + g['header_by'] * h - vsz * 0.355, txt, vsz, 'value' if hi is not None else 'no_data', warnhi, 'end')
    if len(live) > 1 and shows('columns', 'secondary', w, h):
        sp = max(vs[i] for i in live) - min(vs[i] for i in live)
        o.append(c.tl(p + 'secondary', x + w / 2.0, y + g['secondary_by'] * h + ls * 0.36, 'SPREAD ' + fmt(sp, ch0['decimals']), ls, c.muted))
    if anywarn: o.append(edge_band(c, x + w / 2.0, y + h / 2.0, min(w, h), p))
    return o

ENV = [0.65, 0.8, 1.1, 1.25, 1.3, 1.2, 1.15, 1.2, 1.3, 1.25, 1.05, 0.8]
def gforce(c, box, chs, v=None, st='value', flags=('show_value', 'show_peak'), trail=None, p=''):
    x, y, w, h = box; S = min(w, h); g = G['gforce']; cx = x + w / 2.0; top = y + (h - S) / 2; cy = top + g['cy_ratio'] * S; k = g['g_radius_ratio'] * S; o = []
    vsz = pick(VSTEPS, g['value_h_ratio'] * S * c.vs); vy = top + g['value_cy'] * S
    if st == 'unavailable': return [slash(c, p + 'unavailable_mark', cx, cy, S)]
    for i, gg in enumerate(g['rings_g']): o.append('<circle id="%sring_%d" cx="%s" cy="%s" r="%s" fill="none" stroke="%s" stroke-width="%s"/>' % (p, i + 1, n(cx), n(cy), n(gg * k), c.track, g['ring_width_px']))
    rm = g['rings_g'][-1] * k
    o.append(line(p + 'cross_h', cx - rm, cy, cx + rm, cy, c.track, 2.5)); o.append(line(p + 'cross_v', cx, cy - rm, cx, cy + rm, c.track, 2.5))
    if st == 'blocked': return o
    if 'show_peak' in flags and shows('gforce', 'peak_envelope', w, h):
        pts = ' '.join('%s,%s' % (n(cx + r * k * math.sin(math.radians(i * 30))), n(cy - r * k * math.cos(math.radians(i * 30)))) for i, r in enumerate(ENV)); e = g['envelope']
        o.append('<polygon id="%speak_envelope" points="%s" fill="none" stroke="%s" stroke-width="%s" stroke-dasharray="%s" stroke-linejoin="round"/>' % (p, pts, c.accent2, e['width_px'], ' '.join(str(d) for d in e['dash_px'])))
    if shows('gforce', 'ring_label', w, h): o.append(c.tl(p + 'ring_label', cx + 10, cy - k + 28, '1g', 24, c.muted, 'start'))
    txt = '---'
    if st == 'value':
        mag = math.hypot(v[0], v[1]); txt = fmt(mag, 2); lim = g['rings_g'][-1]; t = g['trail']
        sc = lambda a, b: (min(1.0, lim / math.hypot(a, b)) if math.hypot(a, b) else 1)
        xy_ = [(cx + a * k * sc(a, b), cy - b * k * sc(a, b)) for a, b in (trail or []) + [v]]
        for i in range(len(xy_) - 1):
            wd = t['width_min_px'] + (t['width_max_px'] - t['width_min_px']) * i / max(1, len(xy_) - 2)
            o.append(line('%strail_%d' % (p, i + 1), xy_[i][0], xy_[i][1], xy_[i + 1][0], xy_[i + 1][1], c.accent, wd, 'round'))
        dx, dy = xy_[-1]
        o.append('<circle id="%sdot" cx="%s" cy="%s" r="%s" fill="%s"/>' % (p, n(dx), n(dy), n(g['dot_r_ratio'] * S), c.accent))
        o.append('<circle id="%shalo" cx="%s" cy="%s" r="%s" fill="none" stroke="%s" stroke-width="2.5"/>' % (p, n(dx), n(dy), n(g['halo_r_ratio'] * S), c.accent))
        if mag > lim: o.append(tri(p + 'over_range_chevron', cx, cy, math.degrees(math.atan2(-v[1], v[0])), rm + 0.06 * S, rm + 0.02 * S, 0.03 * S, c.foreground))
    if 'show_value' in flags:
        o.append(c.tv(p + 'value', cx - 8, vy, txt, vsz, c.muted if st == 'no_data' else c.foreground))
        if st == 'value': o.append(c.tl(p + 'unit', cx - 8 + len(txt) * vsz * 0.31 + 6, vy + vsz * 0.355, 'g', 28, c.muted, 'start'))
    return o

def series(end=1.42, peak=1.68):
    out = []; n_ = G['strip']['samples']
    for i in range(n_):
        t = i / float(n_ - 1)
        if t < 0.2: v = -0.6 + 0.05 * math.sin(i * 1.3)
        elif t < 0.42: v = -0.6 + (peak + 0.6) * (1 - (1 - (t - 0.2) / 0.22) ** 2.2)
        elif t < 0.6: v = peak - 0.24 * (t - 0.42) / 0.18 + 0.03 * math.sin(i * 1.7)
        elif t < 0.66: v = (peak - 0.24) - 1.2 * math.sin((t - 0.6) / 0.06 * math.pi)
        else: v = (peak - 0.24) + (end - (peak - 0.24)) * (t - 0.66) / 0.34 + 0.04 * math.sin((t - 0.66) * 18) * (1 - t) * 3
        out.append(v)
    out[-1] = end; return out

def strip(c, box, ch, data=None, st='value', flags=FV + ('show_peak',), p=''):
    x, y, w, h = box; g = G['strip']; Pl = g['plot']; cx = x + w / 2.0; m = min(w, h); o = []; mode = g['plot_mode']
    px0, px1, py0, py1 = x + Pl['x0'] * w, x + Pl['x1'] * w, y + Pl['y0'] * h, y + Pl['y1'] * h
    ls = pick(LSTEPS, 0.062 * m); vsz = pick(VSTEPS, g['value_h_of_height'] * h * c.vs)
    sy = lambda v: py1 - clamp((v - ch['min']) / float(ch['max'] - ch['min'])) * (py1 - py0)
    if st == 'unavailable': return [slash(c, p + 'unavailable_mark', cx, y + h / 2.0, m), c.tl(p + 'label', cx, y + g['label_by'] * h, ch['label'], ls, c.muted)]
    og = origin_of(ch, False); lw = max(3, g['line_width_ratio'] * m); body = []
    if st != 'blocked' and data:
        # Sample i of the window's samples at i/(samples - 1) of the plot; bars and steps take every third sample, counted
        # back from the newest, so the newest is always drawn.
        nn = len(data); xs = [px0 + (px1 - px0) * i / float(g['samples'] - 1) for i in range(nn)]; last_warn = st == 'value' and cstate(ch, data[-1])[1]
        if mode == 'bars':
            bw = (px1 - px0) / g['samples'] * 2.0
            body.append('<g id="%splot_bars" fill="%s">%s</g>' % (p, c.accent, ''.join('<rect x="%s" y="%s" width="%s" height="%s"/>' % (n(xs[i] - bw / 2), n(min(sy(data[i]), sy(og))), n(bw), n(max(3, abs(sy(og) - sy(data[i]))))) for i in range((nn - 1) % 3, nn, 3))))
        else:
            if mode == 'steps':
                d = 'M%s %s' % (n(xs[0]), n(sy(data[0]))) + ''.join('H%sV%s' % (n(xs[i]), n(sy(data[i]))) for i in range((nn - 1) % 3 or 3, nn, 3))
            else: d = 'M' + 'L'.join('%s %s' % (n(xs[i]), n(sy(data[i]))) for i in range(nn))
            if mode == 'fill': o.append('<path id="%splot_fill" d="%sL%s %sL%s %sZ" fill="%s"/>' % (p, d, n(xs[-1]), n(sy(og)), n(xs[0]), n(sy(og)), c.fill))
            body.append('<path id="%splot_line" d="%s" fill="none" stroke="%s" stroke-width="%s" stroke-linejoin="round" stroke-linecap="round"/>' % (p, d, c.accent, n(lw)))
        if st == 'value': body.append('<circle id="%send_dot" cx="%s" cy="%s" r="%s" fill="%s"/>' % (p, n(xs[-1]), n(sy(data[-1])), n(g['end_dot_r_ratio'] * m), c.warning if last_warn else c.accent))
        if 'show_peak' in flags:
            ip = max(range(nn), key=lambda i: data[i])
            body.append('<polygon id="%speak_marker" points="%s,%s %s,%s %s,%s" fill="%s"/>' % (p, n(xs[ip]), n(sy(data[ip]) - 9), n(xs[ip] - 12), n(sy(data[ip]) - 29), n(xs[ip] + 12), n(sy(data[ip]) - 29), c.accent2))
    for i, gv in enumerate([ch['min'] + (ch['max'] - ch['min']) * q for q in (1 / 3.0, 2 / 3.0, 1.0)]):
        if abs(gv - og) > 1e-6: o.append(line('%sgrid_%d' % (p, i + 1), px0, sy(gv), px1, sy(gv), c.track, 2.5, 'butt', [4, 7]))
    if 'warn_hi' in ch: o.append(line(p + 'warning_line', px0, sy(ch['warn_hi']), px1, sy(ch['warn_hi']), c.band, 3, 'butt', [8, 7]))
    o.append(line(p + 'origin_line', px0, sy(og), px1, sy(og), c.muted, 2.5))
    if st == 'blocked': return o
    o += body; warn = bool(st == 'value' and data and cstate(ch, data[-1])[1]); txt = fmt(data[-1], ch['decimals']) if st == 'value' else '---'
    if 'show_label' in flags: o.append(c.tl(p + 'label', cx, y + g['label_by'] * h, ch['label'], ls, c.muted))
    if 'show_value' in flags: o += c.value(p, cx, y + g['value_cy'] * h, txt, vsz, st, warn)
    if 'show_peak' in flags and data and shows('strip', 'secondary', w, h): o.append(c.tl(p + 'secondary', cx, y + g['secondary_by'] * h + 12, 'PK ' + fmt(max(data), ch['decimals']), LSTEPS[0], c.foreground))
    if warn: o.append(edge_band(c, cx, y + h / 2.0, m, p))
    return o

REFRUN = lambda r: -0.4 + 2.0 / (1 + math.exp(-(r - 3.7) * 3)) - 0.1 * max(0, r - 5.5)
LIVE = lambda r: -0.4 + 2.08 / (1 + math.exp(-(r - 3.4) * 3))
def xy(c, box, chs, upto=None, st='value', flags=FV, ref=True, p='', gain=1.0):
    x, y, w, h = box; g = G['xy']; Pl = g['plot']; cx = x + w / 2.0; m = min(w, h); o = []; cx_, cy_ = chs
    px0, px1, py0, py1 = x + Pl['x0'] * w, x + Pl['x1'] * w, y + Pl['y0'] * h, y + Pl['y1'] * h
    ls = pick(LSTEPS, 0.062 * m); vsz = pick(VSTEPS, g['value_h_of_height'] * h * c.vs)
    sx = lambda v: px0 + clamp((v - cx_['min']) / float(cx_['max'] - cx_['min'])) * (px1 - px0)
    sy = lambda v: py1 - clamp((v - cy_['min']) / float(cy_['max'] - cy_['min'])) * (py1 - py0)
    if st == 'unavailable': return [slash(c, p + 'unavailable_mark', cx, y + h / 2.0, m), c.tl(p + 'label', cx, y + g['label_by'] * h, cy_['label'], ls, c.muted)]
    o.append('<path id="%saxes" d="M%s %sV%sH%s" fill="none" stroke="%s" stroke-width="2.5"/>' % (p, n(px0), n(py0), n(py1), n(px1), c.muted))
    if st == 'blocked': return o
    rs = [cx_['min'] + (cx_['max'] - cx_['min']) * i / float(g['bins'] - 1) for i in range(g['bins'])]
    if ref: o.append('<path id="%sreference_run" d="M%s" fill="none" stroke="%s" stroke-width="%s" stroke-dasharray="%s"/>' % (p, 'L'.join('%s %s' % (n(sx(r)), n(sy(REFRUN(r / 1000.0)))) for r in rs), c.accent2, g['reference_width_px'], ' '.join(str(d) for d in g['reference_dash_px'])))
    warn = False; txt = '---'
    if st == 'value':
        lv = [r for r in rs if r <= upto] + [upto]; yv = gain * LIVE(upto / 1000.0); warn = cstate(cy_, yv)[1]; txt = fmt(yv, cy_['decimals'])
        o.append('<path id="%slive_trace" d="M%s" fill="none" stroke="%s" stroke-width="%s" stroke-linecap="round" stroke-linejoin="round"/>' % (p, 'L'.join('%s %s' % (n(sx(r)), n(sy(gain * LIVE(r / 1000.0)))) for r in lv), c.accent, n(max(3, g['line_width_ratio'] * m))))
        o.append('<circle id="%sdot" cx="%s" cy="%s" r="%s" fill="%s"/>' % (p, n(sx(upto)), n(sy(yv)), n(g['dot_r_ratio'] * m), c.warning if warn else c.accent))
    if 'show_label' in flags: o.append(c.tl(p + 'label', cx, y + g['label_by'] * h, cy_['label'], ls, c.muted))
    if 'show_value' in flags: o += c.value(p, cx, y + g['value_cy'] * h, txt, vsz, st, warn)
    if shows('xy', 'axis_labels', w, h):
        o.append(c.tl(p + 'axis_min', px0, y + g['axis_labels_by'] * h, fmt(cx_['min'], cx_['decimals']), 24, c.muted, 'start'))
        o.append(c.tl(p + 'axis_max', px1, y + g['axis_labels_by'] * h, fmt(cx_['max'], cx_['decimals']), 24, c.muted, 'end'))
    if warn: o.append(edge_band(c, cx, y + h / 2.0, m, p))
    return o

def overlays(c, which):
    o = []; N = OVERLAYS['built_in_layout_notice']; B = OVERLAYS['degraded_badge']
    if 'notice' in which: o.append(c.tl('built_in_layout_notice', N['cx'], N['baseline_y'], N['text'], N['font_px'], c.muted))
    if 'badge' in which:
        o.append('<circle id="degraded_badge" cx="%s" cy="%s" r="%s" fill="%s"/>' % (B['cx'], B['cy'], B['r'], c.warning))
        o.append(c.tl('degraded_badge_mark', B['cx'], B['cy'] + B['mark_font_px'] * 0.36, B['mark'], B['mark_font_px'], c.background))
    return o
def svg(c, parts, size=REF):
    return '<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 466 466" width="%d" height="%d"><circle id="panel" cx="233" cy="233" r="233" fill="%s"/>%s</svg>' % (size, size, c.background, ''.join(parts))

# ---------------------------------------------------------------- sample channels and the render plan
BOOST = dict(label='BOOST', unit_text='bar', min=-1, max=2, decimals=2, origin=0, warn_hi=1.8)
INTAKE = dict(label='INTAKE', unit_text='\u00b0C', min=0, max=80, decimals=0, warn_hi=60)
COOL = dict(label='COOLANT', unit_text='\u00b0C', min=40, max=130, decimals=0, warn_hi=110)
DUTY = dict(label='DUTY', unit_text='%', min=0, max=100, decimals=0, warn_hi=85)
AFR = dict(label='AFR', unit_text='AFR', min=10, max=18, decimals=1, origin=14.7, target=11.5)
EGT = dict(label='EGT', unit_text='\u00b0C', min=400, max=1000, decimals=0, warn_hi=900)
ACC = dict(label='G', unit_text='g', min=-1.5, max=1.5, decimals=2)
RPMX = dict(label='RPM', unit_text='rpm', min=2000, max=7000, decimals=0)
RPM = dict(label='RPM', unit_text='rpm', min=0, max=9000, decimals=0, warn_hi=7500)
SPEED = dict(label='KM/H', unit_text='km/h', min=0, max=300, decimals=0)
VOLT = dict(label='VOLTS', unit_text='V', min=10, max=16, decimals=1, warn_lo=11.8, warn_hi=15.0)
PCT = dict(label='THROTTLE', unit_text='%', min=0, max=100, decimals=0)
MIL = dict(label='MIL')
TRAIL = [(0, 0.05), (0.02, 0.3), (0.1, 0.52), (0.28, 0.62), (0.5, 0.6), (0.68, 0.52), (0.78, 0.44)]
FULL = [0, 0, 466, 466]; BARB = [80, 183, 306, 100]; LAMPB = [163, 193, 140, 80]
STATES = ['value-low', 'value-mid', 'value-high', 'warning', 'over-range', 'no_data', 'unavailable', 'blocked']
PK = ('show_value', 'show_label', 'show_peak')

def plan(c):
    R = []
    def add(kind, state, bounds, parts, **info): R.append((kind, state, bounds, parts, info))
    for st, v, pk in (('value-low', -0.45, 1.68), ('value-mid', 0.85, 1.68), ('value-high', 1.62, 1.68), ('warning', 1.92, 1.92), ('over-range', 2.35, 2.35)):
        add('dial', st, FULL, dial(c, FULL, BOOST, v, flags=PK, peak=pk), values=[v], peak=pk, variant=0)
    for st in ('no_data', 'unavailable', 'blocked'): add('dial', st, FULL, dial(c, FULL, BOOST, None, st, flags=PK, peak=1.68), peak=1.68, variant=0)
    for st, v in (('value-low', 12), ('value-mid', 38), ('value-high', 55), ('warning', 67), ('over-range', 96)):
        add('number', st, FULL, number(c, FULL, INTAKE, v, flags=PK, peak=max(52, v)), values=[v], peak=max(52, v))
    for st in ('no_data', 'unavailable', 'blocked'): add('number', st, FULL, number(c, FULL, INTAKE, None, st, flags=PK, peak=52))
    for st, v in (('value-low', 12), ('value-mid', 55), ('value-high', 82), ('warning', 93), ('over-range', 104)): add('bar', st, BARB, bar(c, BARB, DUTY, v), values=[v], variant=0)
    for st in ('no_data', 'unavailable', 'blocked'): add('bar', st, BARB, bar(c, BARB, DUTY, None, st), variant=0)
    for st, v in (('value-low', 0), ('value-high', 1)): add('lamp', st, LAMPB, lamp(c, LAMPB, MIL, v), values=[v])
    for st in ('no_data', 'unavailable', 'blocked'): add('lamp', st, LAMPB, lamp(c, LAMPB, MIL, None, st))
    A2 = dict(AFR, warn_hi=16.0)
    for st, v in (('value-low', (-0.45, 14.6)), ('value-mid', (0.85, 12.4)), ('value-high', (1.62, 11.8)), ('warning', (1.92, 11.6)), ('over-range', (2.35, 9.4))): add('dual', st, FULL, dual(c, FULL, (BOOST, A2), v), values=list(v))
    add('dual', 'no_data', FULL, dual(c, FULL, (BOOST, A2), (1.42, None), ('value', 'no_data')), values=[1.42, None], note='inner channel no_data, outer live')
    add('dual', 'unavailable', FULL, dual(c, FULL, (BOOST, A2), None, ('unavailable', 'unavailable')))
    add('dual', 'blocked', FULL, dual(c, FULL, (BOOST, A2), None, ('blocked', 'blocked')))
    E4 = [dict(EGT) for _ in range(4)]
    for st, v in (('value-low', [520, 540, 560, 530]), ('value-mid', [842, 861, 880, 850]), ('value-high', [860, 880, 895, 870]), ('warning', [842, 861, 918, 850]), ('over-range', [842, 861, 1040, 850])): add('columns', st, FULL, columns(c, FULL, E4, v), values=v)
    add('columns', 'no_data', FULL, columns(c, FULL, E4, [842, 861, None, 850], ['value', 'value', 'no_data', 'value']), values=[842, 861, None, 850], note='channel 3 no_data')
    add('columns', 'unavailable', FULL, columns(c, FULL, E4, None, ['unavailable'] * 4)); add('columns', 'blocked', FULL, columns(c, FULL, E4, None, ['blocked'] * 4))
    gn = 'gforce takes no thresholds and has no warning state'
    for st, v, tr in (('value-low', (0.1, 0.05), [(0, 0), (0.05, 0.02)]), ('value-mid', (0.82, 0.37), TRAIL), ('value-high', (1.2, -0.6), [(0.3, 0.2), (0.6, 0.0), (0.9, -0.3), (1.1, -0.5)]), ('over-range', (1.7, 0.4), [(0.9, 0.3), (1.3, 0.35)])):
        add('gforce', st, FULL, gforce(c, FULL, (ACC, ACC), v, trail=tr), values=list(v), note=gn)
    for st in ('no_data', 'unavailable', 'blocked'): add('gforce', st, FULL, gforce(c, FULL, (ACC, ACC), None, st))
    for st, e, pk in (('value-low', -0.45, 0.4), ('value-mid', 0.85, 1.2), ('value-high', 1.42, 1.68), ('warning', 1.92, 1.95), ('over-range', 2.35, 2.4)):
        d = series(e, pk); add('strip', st, FULL, strip(c, FULL, BOOST, d), values=[e], peak=round(max(d), 2))
    add('strip', 'no_data', FULL, strip(c, FULL, BOOST, series(1.42, 1.68)[:48], 'no_data'), note='samples stop at 80% of the window; the gap is on the right')
    add('strip', 'unavailable', FULL, strip(c, FULL, BOOST, None, 'unavailable')); add('strip', 'blocked', FULL, strip(c, FULL, BOOST, None, 'blocked'))
    for st, u, gn_ in (('value-low', 2600, 1.0), ('value-mid', 4050, 1.0), ('value-high', 5200, 1.0), ('warning', 6400, 1.15), ('over-range', 6400, 1.45)):
        add('xy', st, FULL, xy(c, FULL, (RPMX, BOOST), u, gain=gn_), values=[u, round(gn_ * LIVE(u / 1000.0), 2)])
    for st in ('no_data', 'unavailable', 'blocked'): add('xy', st, FULL, xy(c, FULL, (RPMX, BOOST), None, st))
    return R

def extras(c):
    R = []; VB = [193, 83, 80, 300]; QB = [140, 161, 186, 144]; E4 = [dict(EGT) for _ in range(4)]
    R.append(('dial', 'variant1-value-mid', FULL, dial(c, FULL, COOL, 92, variant=1), dict(values=[92], variant=1)))
    R.append(('dial', 'target-value-mid', FULL, dial(c, FULL, dict(BOOST, target=1.2), 0.85, flags=PK, peak=1.68), dict(values=[0.85], target=1.2, variant=0)))
    R.append(('bar', 'variant1-value-mid', VB, bar(c, VB, DUTY, 55, variant=1), dict(values=[55], variant=1)))
    R.append(('bar', 'target-value-mid', BARB, bar(c, BARB, dict(AFR), 12.4), dict(values=[12.4], origin=14.7, target=11.5, variant=0)))
    R.append(('number', 'levelbar-value-mid', QB, number(c, QB, COOL, 92, flags=FV + ('show_level_bar',)), dict(values=[92], flags=['show_value', 'show_label', 'show_level_bar'])))
    R.append(('dual', 'mixed-unavailable', FULL, dual(c, FULL, (BOOST, dict(AFR)), (1.42, None), ('value', 'unavailable')), dict(values=[1.42, None], note='inner channel unavailable, outer live')))
    R.append(('columns', 'mixed-unavailable', FULL, columns(c, FULL, E4, [842, 861, None, 850], ['value', 'value', 'unavailable', 'value']), dict(values=[842, 861, None, 850], note='channel 3 unavailable')))
    R.append(('overlay', 'degraded_badge', FULL, dial(c, FULL, BOOST, 0.85, flags=PK, peak=1.68) + overlays(c, ['badge']), dict(values=[0.85], note='a user layout: the badge alone')))
    R.append(('overlay', 'built_in_layout', FULL, dial(c, FULL, BOOST, 0.85, flags=PK, peak=1.68) + overlays(c, ['notice', 'badge']), dict(values=[0.85], note='the built-in layout: notice and badge together')))
    return R

def slotbox(s): return [s[0] * REF, s[1] * REF, s[2] * REF, s[3] * REF]
RIM_SLOTS = ([0, 0, 1, 1], [0.307, 0.253, 0.386, 0.395], [0.322, 0.682, 0.356, 0.137])
RIM_SLOTS_NEEDLE = ([0, 0, 1, 1], [0.30, 0.60, 0.40, 0.22])
def thumbs(c):
    T = {}
    T['boost_centre_zero'] = dial(c, FULL, BOOST, 1.42, flags=PK, peak=1.68)
    T['sweep_arc'] = dial(c, FULL, dict(label='OIL', unit_text='bar', min=0, max=9, decimals=1, warn_lo=1.0), 4.8)
    T['semicircle_arc'] = dial(c, FULL, COOL, 92, variant=1)
    T['big_number'] = number(c, FULL, INTAKE, 38, flags=PK, peak=52)
    T['linear_bars'] = sum([bar(c, slotbox(s), ch, v, p='bar%d_' % (i + 1)) for i, (s, ch, v) in enumerate((([0.17, 0.2, 0.66, 0.2], PCT, 82), ([0.17, 0.43, 0.66, 0.2], DUTY, 71), ([0.17, 0.66, 0.66, 0.2], dict(PCT, label='ETHANOL'), 64)))], [])
    T['dual_arcs'] = dual(c, FULL, (BOOST, AFR), (1.42, 11.8))
    T['column_set'] = columns(c, FULL, [dict(EGT) for _ in range(4)], [842, 861, 880, 850])
    T['gforce_circle'] = gforce(c, FULL, (ACC, ACC), (0.82, 0.37), trail=TRAIL)
    T['strip_chart'] = strip(c, FULL, BOOST, series())
    T['xy_trace'] = xy(c, FULL, (RPMX, BOOST), 4050)
    NA = dict((k, v) for k, v in AFR.items() if k not in ('origin', 'target'))
    T['number_with_bar'] = number(c, slotbox([0.1, 0.14, 0.8, 0.42]), NA, 11.8, p='number_') + bar(c, slotbox([0.12, 0.58, 0.76, 0.22]), AFR, 11.8, flags=(), p='bar_')
    q = (([0.09, 0.17, 0.4, 0.31], COOL, 92), ([0.51, 0.17, 0.4, 0.31], INTAKE, 38), ([0.09, 0.52, 0.4, 0.31], VOLT, 13.9), ([0.51, 0.52, 0.4, 0.31], SPEED, 112))
    T['quad_split'] = sum([number(c, slotbox(s), ch, v, flags=FV + ('show_level_bar',), p='cell%d_' % (i + 1)) for i, (s, ch, v) in enumerate(q)], [])
    if ST.get('dial') == 'needle':
        T['rim_ring_centre'] = dial(c, FULL, RPM, 6240, flags=(), p='rim_') + number(c, slotbox(RIM_SLOTS_NEEDLE[1]), SPEED, 112, p='centre_')
    else:
        T['rim_ring_centre'] = dial(c, FULL, RPM, 6240, flags=(), p='rim_') + number(c, slotbox(RIM_SLOTS[1]), SPEED, 112, p='centre_') + number(c, slotbox(RIM_SLOTS[2]), RPM, 6240, flags=('show_value',), p='readout_')
    T['status_lamp'] = lamp(c, [103, 173, 260, 120], MIL, 1)
    return T

# ---------------------------------------------------------------- style.json and NOTES.md
def parts_of(kind):
    band = 'blend: warning 60% over track' if ST['band'] == 'blend' else 'warning'
    V = 'foreground; warning in the warning state; muted for no_data'
    glow = [('glow_outer, glow_inner', 'blend of the indicator colour over background; drawn first, under the track')] if ST.get('glow') else []
    if kind == 'dial' and ST.get('dial') == 'needle':
        return [('ticks_minor', 'muted'), ('ticks_major', 'foreground'), ('warning_band_hi / warning_band_lo', 'warning, thin arc at the scale edge'), ('tick_labels', 'foreground, value font'),
                ('target_marker', 'accent2'), ('peak_marker', 'accent2'), ('value_arc', 'accent; warning in the warning state'), ('needle', 'accent; warning in the warning state'),
                ('over_range_chevron', 'foreground'), ('hub', 'foreground'), ('hub_dot', 'background'), ('edge_band', 'warning'), ('value', V), ('unit', 'muted'), ('label', 'muted'), ('unavailable_mark', 'muted')]
    D = {
     'dial': glow + [('track', 'track'), ('warning_band_hi / warning_band_lo', band), ('indicator', 'accent; warning in the warning state'), ('over_range_chevron', 'foreground'), ('zero_mark', 'foreground'),
              ('target_marker', 'accent2'), ('peak_marker', 'accent2'), ('edge_band', 'warning'), ('value', V), ('label', 'muted'), ('unit', 'muted'), ('secondary', 'foreground'), ('unavailable_mark', 'muted')],
     'number': [('level_track', 'track'), ('level_indicator', 'accent; warning in the warning state'), ('value', V), ('label', 'muted'), ('unit', 'muted'), ('secondary', 'foreground'), ('edge_band', 'warning'), ('unavailable_mark', 'muted')],
     'bar': glow + [('track', 'track'), ('warning_band_hi / warning_band_lo', band), ('indicator', 'accent; warning in the warning state'), ('over_range_chevron', 'foreground')] + ([('pointer', 'foreground')] if ST.get('thin_bars') else []) +
            [('origin_mark', 'foreground'), ('target_marker', 'accent2'), ('label', 'muted'), ('value', V), ('unavailable_mark', 'muted')],
     'lamp': [('disc', 'warning when on; track when off; muted outline for no_data; track outline for blocked'), ('no_data_mark', 'muted'), ('label', 'foreground when on; muted otherwise'), ('unavailable_mark', 'muted')],
     'dual': ([('outer_glow_*, inner_glow_*', 'blend of each indicator colour over background; drawn first')] if ST.get('glow') else []) + [('outer_track / inner_track', 'track'), ('outer_warning_band_* / inner_warning_band_*', band),
              ('outer_indicator', 'accent; warning'), ('inner_indicator', 'accent2; warning'), ('outer_value / inner_value', V), ('outer_unavailable_mark / inner_unavailable_mark', 'muted, in place of that value'),
              ('outer_dot', 'accent'), ('inner_dot', 'accent2'), ('outer_label / inner_label', 'muted'), ('divider', 'track'), ('edge_band', 'warning'), ('unavailable_mark', 'muted, when both channels are unavailable')],
     'columns': [('colN_track', 'track'), ('colN_unavailable_mark', 'muted, in place of that track'), ('colN_indicator', 'accent; warning beyond a threshold'), ('highest_marker', 'foreground'),
                 ('colN_number', 'foreground for the highest; muted otherwise'), ('warning_line_hi / warning_line_lo', band + ', dashed'), ('label', 'muted'), ('value', V), ('secondary', 'muted'), ('edge_band', 'warning'), ('unavailable_mark', 'muted')],
     'gforce': [('ring_1..3', 'track'), ('cross_h / cross_v', 'track'), ('peak_envelope', 'accent2, dashed stroke, no fill'), ('ring_label', 'muted'), ('trail_1..N', 'accent, width grows toward the dot'),
                ('dot', 'accent'), ('halo', 'accent'), ('over_range_chevron', 'foreground'), ('value', 'foreground; muted for no_data'), ('unit', 'muted'), ('unavailable_mark', 'muted')],
     'strip': ([('plot_fill', 'blend: accent 25% over background')] if ST['plot'] == 'fill' else []) + [('grid_1..3', 'track, dashed'), ('warning_line', band + ', dashed'), ('origin_line', 'muted'),
               (('plot_bars', 'accent') if ST['plot'] == 'bars' else ('plot_line', 'accent')), ('end_dot', 'accent; warning'), ('peak_marker', 'accent2'), ('label', 'muted'), ('value', V), ('secondary', 'foreground'), ('edge_band', 'warning'), ('unavailable_mark', 'muted')],
     'xy': [('axes', 'muted'), ('reference_run', 'accent2, dashed'), ('live_trace', 'accent'), ('dot', 'accent; warning'), ('label', 'muted'), ('value', V), ('axis_min / axis_max', 'muted'), ('edge_band', 'warning'), ('unavailable_mark', 'muted')],
    }
    return D[kind]
def size_steps(kind):
    """Which parts a kind shows at a size, the same in every style. The drawing asks shows(), so the steps here are the
    ones the kinds are drawn by. fine_line's larger minimum sizes are its widget minimums (the catalogue's
    style_exceptions), not other steps: a full-face fine_line dial or dual keeps its label, unit and peak line."""
    needle = ST.get('dial') == 'needle'
    S = {'dial': [dict(min_bounds_px=380, show=['value', 'label', 'unit', 'tick_labels', 'peak_marker'] if needle else ['value', 'label', 'unit', 'secondary', 'peak_marker']),
                  dict(min_bounds_px=220, show=['value', 'label', 'tick_labels', 'peak_marker'] if needle else ['value', 'label', 'peak_marker']), dict(min_bounds_px=120, show=['value'])],
         'dual': [dict(min_bounds_px=380, show=['value', 'label']), dict(min_bounds_px=200, show=['value'])],
         'gforce': [dict(min_bounds_px=300, show=['value', 'ring_label', 'peak_envelope']), dict(min_bounds_px=180, show=['value'])],
         'number': [dict(min_height_px=380, show=['value', 'label', 'unit', 'secondary']), dict(min_height_px=300, show=['value', 'label', 'unit']), dict(min_height_px=64, show=['value', 'label'])],
         'bar': [dict(min_height_px=48, show=['value', 'label'])], 'lamp': [dict(min_height_px=48, show=['label'])],
         'columns': [dict(min_height_px=380, show=['value', 'label', 'numbers', 'secondary']), dict(min_height_px=200, show=['value', 'label', 'numbers'])],
         'strip': [dict(min_height_px=380, show=['value', 'label', 'secondary']), dict(min_height_px=160, show=['value', 'label'])],
         'xy': [dict(min_height_px=300, show=['value', 'label', 'axis_labels']), dict(min_height_px=200, show=['value', 'label'])]}
    return S[kind]
KIND_FIELDS = {'dial': dict(channels=1, thresholds='per channel', origin_target=True, variants=[0, 1]), 'number': dict(channels=1, thresholds='per channel', origin_target=False),
               'bar': dict(channels=1, thresholds='per channel', origin_target=True, variants=[0, 1]), 'lamp': dict(channels=1, thresholds='none', origin_target=False),
               'dual': dict(channels=2, thresholds='per channel', origin_target=True), 'columns': dict(channels='2 to 8', thresholds='channel 0 only, applied to all', origin_target=False),
               'gforce': dict(channels=2, thresholds='none', origin_target=False), 'strip': dict(channels=1, thresholds='per channel', origin_target=False),
               'xy': dict(channels=2, thresholds='per channel', origin_target=False)}
def style_json():
    pals = []
    for pal in ST['palettes']:
        c = C(pal)
        pals.append(dict(palette_id=pal['palette_id'], face=pal['face'], single_hue=c.mono, font_id=pal['font_id'], value_scale=pal['value_scale'],
                         roles={k: dict(hex=v, rgb565=rgb565(v)) for k, v in zip(ROLES, pal['roles'])}, blends=c.blends()))
    kinds = {}
    for k in G:
        variants = [0, 1] if k in ('dial', 'bar') else [0]
        kinds[k] = dict(ref_size_px=REF, ratio_base=('S = min(width, height), centred in bounds' if k in ('dial', 'dual', 'gforce') else 'own width and height, as each field is named'),
                        fields=KIND_FIELDS[k], content_shape={str(v): content_shapes(k, v, ('show_peak',) if k == 'number' else ()) for v in variants} if len(variants) > 1 else content_shapes(k, 0, ('show_peak',) if k == 'number' else ()),
                        geometry=G[k], draw_order=[dict(part=a, color=b) for a, b in parts_of(k)], size_steps=size_steps(k))
    kinds['number']['content_shape_with_level_bar'] = content_shapes('number', 0, ('show_level_bar',))
    return dict(
        style_id=ST['style_id'], name=ST['name'], spec_version=3, intent=ST['intent'], angle_convention="0 = 3 o'clock, clockwise", palettes=pals,
        type=dict(value_font=dict(source='palette.font_id', steps_px=VSTEPS, glyphs='0123456789.-+:', tier='T1', rule='largest step not above the target height; the smallest step if none fits'),
                  **({'numeral_font': dict(source='palette.font_id', steps_px=NSTEPS, glyphs='0123456789-', tier='T1',
                                           rule='the printed scale\'s numerals, in the value font: the largest step not above numeral_h_ratio x S x value_scale; the smallest step if none fits. The bitmap value fonts carry no numeral sizes, so that build draws them in the label font at the label step')}
                     if ST.get('dial') == 'needle' else {}),
                  label_font=dict(family='Montserrat', weight=500, steps_px=LSTEPS, glyphs='printable ASCII', tier='T1'),
                  unit_font=dict(family='Montserrat', weight=500, steps_px=LSTEPS, glyphs='printable ASCII plus U+00B0', tier='T1'),
                  text_baseline='text is centred on its position; value baseline = centre + 0.355 x font size'),
        content_shape_rule='content_shape is the outer edge of what the kind draws, as ratios of its bounds (of S for radial kinds). The Console checks these shapes, not the bounds rectangle, against the safe circle of radius %d. The warning edge_band is outside the shape on purpose. A dial or dual circle names keep_clear, a rectangle in the same ratios of S at the open bottom of its sweep: the circle minus that rectangle is what the kind draws, so a shape wholly inside the rectangle neither overlaps nor crowds it.' % SAFE_R,
        kinds=kinds,
        states=dict(
            value='Indicator from the origin to the value. Origin is the channel origin on dial, bar and dual; otherwise 0 if the scale spans 0, else the minimum.',
            warning=dict(trigger='value above warn_hi or below warn_lo of its channel; clears after returning inside by 2% of the span',
                         changes=['indicator -> warning role', 'value text -> warning role' if not any(C(p_).mono for p_ in ST['palettes']) else 'value text -> warning role; on single-hue palettes the value is drawn inverted, background text on a foreground value_box', 'edge_band appears: blinks at 2 Hz for 3 s, then stays lit']),
            over_range='Indicator stops at the scale end. over_range_chevron appears just past that end. The value text shows the true number.',
            no_data='Indicator removed. Value text is --- in muted. Track, label and peak marker stay.',
            unavailable='Track, indicator and value removed. unavailable_mark, one diagonal line in muted, crosses the widget. The label stays.',
            blocked='Only the track and other static chrome. No text.',
            per_channel='dual and columns hold one state per channel; a missing channel gets its own small unavailable_mark or a --- value. gforce and xy are no_data if either channel is.'),
        overlays=OVERLAYS,
        motion=dict(indicator_easing_ms=120, notes='Ease the arc end, bar end or needle only. Text changes are immediate. Nothing animates across the whole face.'),
        tiers=dict(T1=['all geometry', 'draw order', 'part colours', 'font steps', 'size_steps', 'content_shape', 'state appearance', 'overlays', 'blend ratios'],
                   T2=['palette roles', 'font_id', 'value_scale', 'kind', 'channels', 'variant', 'flags', 'param', 'reference_run']),
        constraints_broken=[s for s in ['Background is a palette role, not always #000000.' if any(p_['roles'][0] != '#000000' for p_ in ST['palettes']) else None,
                            'edge_band sits 2 to 9 px from the bounds edge, outside the 8 px safe margin; it repeats what the indicator colour already says.',
                            'On light palettes static chrome is bright, because the whole face is lit.' if any(p_['face'] == 'light' for p_ in ST['palettes']) else None,
                            'The printed scale and numerals are static and bright; on this style the scale is the reading.' if ST.get('dial') == 'needle' else None] if s])

def notes_md(nimg):
    L = ['# %s: notes' % ST['style_id'], '', ST['intent'], '', '## Essential to the style', ''] + ['- ' + s for s in ST['essential']]
    L += ['', '## May be dropped if it costs too much', '', '- `zero_mark` and `target_marker`. The origin is still clear from where the fill or the value arc starts.',
          '- `peak_envelope` and `halo` on `gforce`.', '- `divider` between the two `dual` values.', '- The `secondary` line (peak readout), where the style draws one.']
    if ST.get('glow'): L.append('- The glow layers. Without them the style matches `rounded_ring` with a thinner ring.')
    if ST['plot'] == 'fill': L.append('- `plot_fill` under the `strip` line.')
    L += ['', '## Rules that are easy to miss', '', '- **Origin.** The indicator runs from the origin to the value, not from the scale minimum.',
          '- **Warning bands are static.** They are drawn only when the channel has a threshold.',
          '- **Blends.** Every blended colour is listed per palette in `style.json`, against the part beneath it. No part is blended twice.',
          '- **`gforce` and `lamp`** take no thresholds and have no warning state.', '- **`dual` and `columns`** hold one state per channel.']
    if ST['mode'] in ('segments', 'ticks'):
        L.append('- **Counts.** A track holds as many segments or ticks as its length allows at the style\'s pitch, never a fixed number (`count_rule` in `style.json`): the arc\'s centre line over its sweep, a bar\'s or a column\'s track. A smaller widget has fewer, of the same size and gap, and each of dual\'s rings counts its own.')
        L.append('- **Snapping.** Arc and bar ends are rounded to the nearest segment or tick (a tie, or within 1/1000 below one, going up), and patterns are aligned to the start of the track.')
    if ST.get('glow'): L.append('- **Glow order.** The glow layers are drawn first, then the track, then the indicator, so the glow shows only outside the ring and is blended against the background alone.')
    if ST.get('dial') == 'needle': L.append('- **Needle.** It is removed in `no_data` and `unavailable`; the hub stays in `no_data` and `blocked`. Numerals above 1,000 are shown in thousands.')
    if any(C(p_).mono for p_ in ST['palettes']): L.append('- **Single-hue palettes** draw the warning value inverted: `background` text on a `foreground` box named `value_box`.')
    L += ['', '## Sizes', '', 'Fonts are bitmaps at fixed steps: 140, 84 and 44 px for values, 34, 28, 24 and 14 px for labels. A widget takes the largest step not above its target height, and the smallest if none fits. Values that the canvas drew near 200 px are 140 px here until the run-time font test.',
          '', '## Where the panel rules changed the drawing', '', '- Rings and scales sit 10 px from the edge.' if not ST.get('glow') else '- The outer glow sits 10 px from the edge, and the ring 29 px.'] + ['- ' + s for s in ST['changed']]
    L.append('- The g-force plot is 0.24 of the size per g, not 0.223, and its reading sits at 0.86, not 0.83: the plot is larger, and the reading stays below it and above the degraded badge.')
    L += ['', '## Content shapes and overlays', '', 'Each kind lists its drawn extent in `style.json` as `content_shape`. The Console checks those shapes against the safe circle, so a full-face dial passes. A dial and a dual name `keep_clear`, the open bottom of their sweep, where they draw nothing: the degraded badge sits there on a full-face dial without touching it.',
          'The degraded badge is 32 px across at `(233, 439)` and is drawn last. The built-in-layout notice is 24 px text above it and appears only on the built-in layout.',
          '', '## Golden images', '', '%d images, listed in `renders/index.json` with kind, state, bounds, values and palette. Pixels outside the circle are `#202020` and are not compared. The first palette has every state. Each other palette has one image per kind.' % nimg, '']
    return '\n'.join(L)

def set_style(st):
    global ST, G
    ST = st; G = geometry(st)

def main():
    out = sys.argv[1]; jobs = []; idx = []
    for st in STYLES:
        set_style(st); sdir = os.path.join(out, 'schema', 'gauge_styles', st['style_id'])
        c0 = C(st['palettes'][0]); index = []
        for kind, state, bounds, parts, info in plan(c0) + extras(c0):
            name = '%s-%s' % (kind, state); jobs.append((st['style_id'], name, svg(c0, parts)))
            index.append(dict(file=name + '.png', kind=kind, state=state, bounds=bounds, palette=st['palettes'][0]['palette_id'], **info))
            if kind != 'overlay':
                d = farthest(bounds, kind, info.get('variant', 0), info.get('flags', ('show_peak',) if kind == 'number' else ()))
                assert d <= SAFE_R + 0.6, (st['style_id'], name, d)
            if kind == 'gforce' and bounds == FULL:
                # A full-face g-force plot, and its reading below it, stay above the degraded badge's zone.
                B = OVERLAYS['degraded_badge']
                for sh in content_shapes('gforce'):
                    e = shape_extent(bounds, sh); low = e[2] + e[3] if e[0] == 'circle' else e[2] + e[4]
                    assert low <= B['cy'] - B['r'], (st['style_id'], name, low)
            if state == 'value-mid' or (kind == 'lamp' and state == 'value-high'): wr(os.path.join(sdir, 'kinds', kind + '.svg'), svg(c0, parts))
        for pal in st['palettes'][1:]:
            c = C(pal)
            for kind, state, bounds, parts, info in plan(c):
                if state == 'value-mid' or (kind == 'lamp' and state == 'value-high') or (c.mono and state == 'warning'):
                    name = '%s-%s-%s' % (kind, state, pal['palette_id']); jobs.append((st['style_id'], name, svg(c, parts)))
                    index.append(dict(file=name + '.png', kind=kind, state=state, bounds=bounds, palette=pal['palette_id'], **info))
        wj(os.path.join(sdir, 'style.json'), style_json())
        wj(os.path.join(sdir, 'renders', 'index.json'), dict(size=[466, 466], outside_circle='#202020, not part of any comparison', images=index))
        wr(os.path.join(sdir, 'NOTES.md'), notes_md(len(index)))
        for tid, parts in thumbs(c0).items(): wr(os.path.join(out, 'schema', 'gauge_catalogue', 'thumbs', '%s-%s.svg' % (tid, st['style_id'])), svg(c0, parts, 96))
        idx.append(dict(style_id=st['style_id'], name=st['name'], palettes=[p_['palette_id'] for p_ in st['palettes']], kinds=list(G.keys()), highest_tier='T2', golden_images=len(index)))
    wj(os.path.join(out, 'schema', 'gauge_styles', 'index.json'), dict(styles=idx, system_screens='_system/system.json'))
    wj(os.path.join(out, '_jobs.json'), jobs)
    print(len(jobs), 'images planned for', len(STYLES), 'styles')

if __name__ == '__main__':
    main()
