// The typefaces the preview draws with: each palette's value face and Montserrat for labels
// (docs/18-gauge-styles.md "Fonts").
//
// The Console ships the same @fontsource files `tools/gauge_gen/` drew the golden images with,
// pinned to the same versions in `package.json`; `scripts/copy_assets.mjs` copies each face's
// latin WOFF2 and its licence into `dist/renderer/fonts/` and writes `fonts.css`. A face's family
// and weight here are the ones that file declares.

import type { ValueFontId } from "../domain/gauge_enums";

export interface FontFace {
    family: string;
    weight: number;
    /** The @fontsource package, without its scope. */
    package_name: string;
}

const face = (family: string, weight: number, package_name: string): FontFace => ({ family, weight, package_name });

/** Every palette's value face, by `font_id`. */
export const VALUE_FACES: Readonly<Record<ValueFontId, FontFace>> = {
    nunito_800: face("Nunito", 800, "nunito"),
    outfit_500: face("Outfit", 500, "outfit"),
    inter_600: face("Inter", 600, "inter"),
    manrope_700: face("Manrope", 700, "manrope"),
    barlow_condensed_600: face("Barlow Condensed", 600, "barlow-condensed"),
    oswald_500: face("Oswald", 500, "oswald"),
    jost_500: face("Jost", 500, "jost"),
    russo_one_400: face("Russo One", 400, "russo-one"),
    orbitron_600: face("Orbitron", 600, "orbitron"),
    audiowide_400: face("Audiowide", 400, "audiowide"),
    bebas_neue_400: face("Bebas Neue", 400, "bebas-neue"),
    space_grotesk_600: face("Space Grotesk", 600, "space-grotesk"),
    teko_600: face("Teko", 600, "teko"),
    saira_condensed_700: face("Saira Condensed", 700, "saira-condensed"),
    share_tech_mono_400: face("Share Tech Mono", 400, "share-tech-mono"),
    saira_condensed_600: face("Saira Condensed", 600, "saira-condensed"),
    chakra_petch_600: face("Chakra Petch", 600, "chakra-petch"),
    inter_300: face("Inter", 300, "inter"),
    jetbrains_mono_500: face("JetBrains Mono", 500, "jetbrains-mono")
};

/** Labels, units and secondary lines, in every palette. */
export const LABEL_FACE: FontFace = face("Montserrat", 500, "montserrat");

/** Every face the preview loads, each once. */
export const ALL_FACES: readonly FontFace[] = [...Object.values(VALUE_FACES), LABEL_FACE];

/** A face's latin WOFF2 file inside its package, as @fontsource names it. */
export const face_file = (font: FontFace): string => `${font.package_name}-latin-${String(font.weight)}-normal.woff2`;
