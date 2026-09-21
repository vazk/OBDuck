// The signal definitions live in schema/signals.yaml and are emitted beside this adapter.
// Keep this structural: the display domain owns the narrow interface it needs, while the
// generated dictionary remains the only owner of signal names, units, and value types.

import { SIGDICT_SHA256, SIGNALS } from "./generated";
import type { SignalCatalogEntry } from "../domain/model";

// The compiler/service keeps the catalog's content identity beside the structural entries. A
// caller should use this value instead of inventing a label for the selected dictionary.
export const SIGNAL_CATALOG_ID = SIGDICT_SHA256;
export const SIGNAL_CATALOG: readonly SignalCatalogEntry[] = SIGNALS;
