// Flat ESLint config.
//
// The naming rules are not taste: the repository's style guide is binding, and several
// agents write into this package. A lint rule is the only thing that keeps `snake_case`
// functions, `PascalCase` types and `UPPER_CASE` constants true after the first week.
//
// Type-aware linting is deliberately not enabled in W0. It needs a project service wired
// across three tsconfigs and is slower; `npm run typecheck` already covers type errors.

import js from "@eslint/js";
import tseslint from "typescript-eslint";

/** Names forced on us by JavaScript or by an external API; renaming them breaks behaviour. */
const RESERVED_METHOD_NAMES = "^(toString|toJSON)$";

export default tseslint.config(
    {
        // gauge_styles_generated.ts is tools/gen_gauge_styles.py's output, copied byte for byte
        // from schema/generated/ (its test holds the copy to the source); its names are the
        // generator's.
        ignores: ["dist/**", "node_modules/**", "src/display_studio/preview/gauge_styles_generated.ts"]
    },
    {
        files: ["**/*.mjs"],
        languageOptions: {
            ecmaVersion: 2022,
            sourceType: "module"
        },
        ...js.configs.recommended
    },
    {
        files: ["src/**/*.ts", "*.ts", "*.mts"],
        extends: [js.configs.recommended, ...tseslint.configs.recommended],
        rules: {
            eqeqeq: ["error", "always"],
            "no-console": "error",
            "prefer-const": "error",
            "@typescript-eslint/consistent-type-imports": ["error", { fixStyle: "separate-type-imports" }],
            "@typescript-eslint/naming-convention": [
                "error",
                { selector: "default", format: ["snake_case"], leadingUnderscore: "allow" },
                { selector: "import", format: null },
                { selector: ["objectLiteralProperty", "typeProperty", "typeMethod"], format: null },
                { selector: "variable", format: ["snake_case", "UPPER_CASE"], leadingUnderscore: "allow" },
                { selector: "variable", modifiers: ["destructured"], format: null },
                {
                    selector: "parameter",
                    format: ["snake_case"],
                    leadingUnderscore: "allow",
                    filter: { regex: "^_+$", match: false }
                },
                { selector: "typeLike", format: ["PascalCase"] },
                { selector: "enumMember", format: ["UPPER_CASE"] },
                {
                    selector: ["classMethod", "classProperty"],
                    format: ["snake_case"],
                    leadingUnderscore: "allow"
                },
                { selector: "classMethod", format: null, filter: { regex: RESERVED_METHOD_NAMES, match: true } }
            ]
        }
    },
    {
        // The verification runner and the renderer are the two places that legitimately write
        // to an output stream. Everything else must route through a real reporting path.
        files: ["src/verify/**/*.ts"],
        rules: { "no-console": "off" }
    }
);
