#!/usr/bin/env python3
"""Generate the committed nanopb sources from `schema/*.proto` (D-059).

    schema/control.proto      (+ .options) -> schema/generated/control.pb.{c,h}
    schema/display.proto      (+ .options) -> schema/generated/display.pb.{c,h}
    schema/usb.proto          (+ .options) -> schema/generated/usb.pb.{c,h}
    schema/provisioning.proto (+ .options) -> schema/generated/provisioning.pb.{c,h}
    schema/admin.proto        (+ .options) -> schema/generated/admin.pb.{c,h}

Usage:

    python3 tools/gen_nanopb.py                write the generated sources
    python3 tools/gen_nanopb.py --check        fail if anything on disk is stale (CI)
    python3 tools/gen_nanopb.py --where        print the tools this run would use

D-059: the runtime is vendored in `lib_firmware/components/nanopb` and the
generated `.pb.c`/`.pb.h` are committed, with CI re-running generation as a check
step, exactly as `tools/gen_schema.py` outputs already work. Nothing at build
time needs a generator or a network.

Two properties are enforced rather than assumed, because both fail silently:

1.  **The generator's version must equal the vendored runtime's.** A generator
    and a runtime from different versions produce encoding bugs nobody looks
    for, which is the whole reason D-059 pins both. `versions.json` holds the
    one pin; this script reads it and refuses a generator that disagrees.

2.  **No field may decode to `pb_callback_t`.** A `bytes`, `string` or repeated
    field with no `max_size`/`max_count` compiles to a callback instead of a
    fixed array, so the RT path stops being allocation-free. nanopb does this
    quietly: an options file it cannot find produces a working header in which
    every bound is gone. That is not a hypothetical - it is what happens if the
    `.options` beside a `.proto` stops being discoverable, and it is why this
    script counts callbacks in its own output and fails on the first one.

Finding the generator. There is no pip route to the pinned version (D-065): the
nanopb repository root carries no `setup.py` and no `pyproject.toml` at that tag,
so pip reports "does not appear to be a Python project", and PyPI stops at
0.4.9.1. The route of record is a checkout of the tag, fetched by
`tools/vendor_nanopb.py --fetch`; `versions.json` says so. This script accepts
either source below and version-checks whichever it finds:

    --nanopb-root DIR / OBDUCK_NANOPB_ROOT   a checkout of the pinned tag
    protoc-gen-nanopb on PATH                a pip install, by whatever means

Exit status: 0 generated or up to date, 1 stale, 2 a real failure, 3 the
generator or protoc is unavailable so nothing was checked. CI maps 3 to a loud
skip rather than a green tick.
"""

import argparse
import json
import os
import shutil
import subprocess
import sys
import tempfile

REPO_ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
DEFAULT_SCHEMA_DIR = os.path.join(REPO_ROOT, "schema")
DEFAULT_OUT_DIR = os.path.join(REPO_ROOT, "schema", "generated")
VERSIONS_PATH = os.path.join(REPO_ROOT, "versions.json")
VENDORED_PB_H = os.path.join(
    REPO_ROOT, "lib_firmware", "components", "nanopb", "include", "pb.h"
)

# Order matters: usb.proto imports control.proto and display.proto, provisioning.proto and
# admin.proto import control.proto, and all are generated in one protoc invocation so the
# imports resolve without a second proto_path.
PROTO_FILES = ("control.proto", "display.proto", "usb.proto", "provisioning.proto", "admin.proto")
GENERATED_SUFFIXES = (".pb.h", ".pb.c")

EXIT_OK = 0
EXIT_STALE = 1
EXIT_FAILED = 2
EXIT_UNAVAILABLE = 3


class Unavailable(Exception):
    """A tool this script needs is not installed. Not a failure, a skip."""


class GeneratorError(Exception):
    """Something this script must not paper over."""


def pinned_nanopb_tag():
    """Return the nanopb tag `versions.json` pins, e.g. `nanopb-0.4.9.2`."""
    with open(VERSIONS_PATH, "r", encoding="utf-8") as handle:
        pins = json.load(handle)
    try:
        return pins["nanopb"]["git_tag"]
    except (KeyError, TypeError):
        raise GeneratorError("versions.json has no nanopb.git_tag pin")


def vendored_runtime_version():
    """Return the `NANOPB_VERSION` the vendored `pb.h` declares."""
    if not os.path.exists(VENDORED_PB_H):
        raise GeneratorError(
            "the vendored runtime is missing: {0} does not exist".format(
                os.path.relpath(VENDORED_PB_H, REPO_ROOT)
            )
        )
    with open(VENDORED_PB_H, "r", encoding="utf-8") as handle:
        for line in handle:
            if line.startswith("#define NANOPB_VERSION"):
                return line.split('"')[1]
    raise GeneratorError(
        "{0} declares no NANOPB_VERSION".format(os.path.relpath(VENDORED_PB_H, REPO_ROOT))
    )


def find_protoc():
    protoc = shutil.which("protoc")
    if protoc is None:
        raise Unavailable("protoc is not on PATH")
    return protoc


def vendor_cache_root():
    """Where `tools/vendor_nanopb.py` keeps its checkout of the pinned tag."""
    completed = subprocess.run(
        [sys.executable, os.path.join(REPO_ROOT, "tools", "vendor_nanopb.py"), "--print-root"],
        capture_output=True,
        text=True,
        check=False,
    )
    if completed.returncode != 0:
        return None
    return completed.stdout.strip() or None


def find_plugin(nanopb_root):
    """Return `(plugin_path, proto_include_dir)` for the nanopb protoc plugin."""
    if nanopb_root:
        plugin = os.path.join(nanopb_root, "generator", "protoc-gen-nanopb")
        if not os.path.exists(plugin):
            raise GeneratorError(
                "{0} is not a nanopb checkout: {1} does not exist".format(nanopb_root, plugin)
            )
        return plugin, os.path.join(nanopb_root, "generator", "proto")

    # The checkout tools/vendor_nanopb.py made, if there is one. Preferred over PATH
    # because it is provably the same tag the runtime was vendored from.
    cached = vendor_cache_root()
    if cached:
        plugin = os.path.join(cached, "generator", "protoc-gen-nanopb")
        if os.path.exists(plugin):
            return plugin, os.path.join(cached, "generator", "proto")

    plugin = shutil.which("protoc-gen-nanopb")
    if plugin is None:
        raise Unavailable(
            "no nanopb generator found. Run 'python3 tools/vendor_nanopb.py --fetch' to "
            "clone the tag versions.json pins, point --nanopb-root or OBDUCK_NANOPB_ROOT at "
            "a checkout, or put protoc-gen-nanopb on PATH"
        )
    # A pip-installed plugin carries its own nanopb.proto; protoc finds it
    # through the plugin rather than through a proto_path.
    return plugin, None


def python_with_protobuf():
    """Return an interpreter that can import google.protobuf, or None.

    `sys.executable` is not automatically the right one. Sourcing ESP-IDF's `export.sh` puts
    its own interpreter first on PATH, and that one has no `protobuf` package, so a developer
    who set up a shell for `make firmware-build` would watch this tool refuse to read a
    generator version that is sitting right there. The symptom pointed nowhere near the cause,
    so the tool now looks for an interpreter that works instead of assuming its own does.
    """
    # Every python on PATH, in PATH order, not just the first. shutil.which() stops at the
    # first match, which under a sourced ESP-IDF is exactly the interpreter that does not
    # work; the one that does is usually further down the same PATH.
    candidates = [sys.executable]
    for directory in os.environ.get("PATH", "").split(os.pathsep):
        if not directory:
            continue
        for name in ("python3", "python"):
            candidate = os.path.join(directory, name)
            if os.path.isfile(candidate) and os.access(candidate, os.X_OK):
                candidates.append(candidate)
    candidates.extend(["/usr/bin/python3", "/usr/local/bin/python3", "/opt/homebrew/bin/python3"])

    seen = set()
    for candidate in candidates:
        if not candidate or candidate in seen or not os.path.exists(candidate):
            continue
        seen.add(candidate)
        try:
            completed = subprocess.run(
                [candidate, "-c", "import google.protobuf"],
                capture_output=True,
                text=True,
                check=False,
            )
        except OSError:
            continue
        if completed.returncode == 0:
            return candidate
    return None


def plugin_version(plugin, interpreter):
    """Return the version string the generator reports, or None."""
    generator = os.path.join(os.path.dirname(plugin), "nanopb_generator.py")
    command = [interpreter, generator, "--version"] if os.path.exists(generator) else None
    if command is None:
        command = [shutil.which("nanopb_generator") or "nanopb_generator", "--version"]
    try:
        completed = subprocess.run(command, capture_output=True, text=True, check=False)
    except OSError:
        return None
    if completed.returncode != 0:
        return None
    return completed.stdout.strip() or None


def check_versions_agree(plugin, interpreter=None):
    """Refuse a generator whose version differs from the pin or the runtime."""
    pinned = pinned_nanopb_tag()
    vendored = vendored_runtime_version()
    if interpreter is None:
        interpreter = python_with_protobuf()
    if interpreter is None:
        raise GeneratorError(
            "no Python interpreter on this machine can import google.protobuf, which the "
            "nanopb generator needs. Install the protobuf package for the interpreter you "
            "intend to use. Note that ESP-IDF's export.sh puts its own interpreter first on "
            "PATH and that one does not carry protobuf."
        )
    if vendored != pinned:
        raise GeneratorError(
            "the vendored runtime is {0} but versions.json pins {1}. Re-vendor from the "
            "pinned tag; a runtime and a generator at different versions is exactly the "
            "mismatch D-059 exists to prevent.".format(vendored, pinned)
        )

    reported = plugin_version(plugin, interpreter)
    if reported is None:
        raise GeneratorError(
            "could not read the nanopb generator's version from {0} using {1}. Refusing to "
            "generate rather than risk a version skew against the vendored {2} runtime. The "
            "usual cause is an interpreter without the protobuf package.".format(
                plugin, interpreter, vendored
            )
        )
    if reported != pinned:
        raise GeneratorError(
            "the nanopb generator reports {0} but versions.json pins {1} and the vendored "
            "runtime is {2}. A generator and a runtime at different versions produce "
            "encoding bugs nobody looks for (D-059).".format(reported, pinned, vendored)
        )
    return pinned


def protoc_environment(interpreter):
    """Return an environment in which the plugin shim resolves the right interpreter.

    `protoc-gen-nanopb` starts with `#!/usr/bin/env python3`, so protoc runs it under whatever
    `python3` PATH offers. With ESP-IDF sourced that is its bundled interpreter, which has no
    protobuf package, and the plugin dies with an import error attributed to protoc. Putting
    the chosen interpreter's directory first makes the shim pick the one already proven to
    work.
    """
    environment = dict(os.environ)
    if interpreter:
        directory = os.path.dirname(interpreter)
        if directory:
            environment["PATH"] = directory + os.pathsep + environment.get("PATH", "")
    return environment


def generate_into(directory, schema_dir, protoc, plugin, proto_include, interpreter=None):
    """Run protoc into `directory`. Returns `{filename: text}`."""
    command = [
        protoc,
        "--plugin=protoc-gen-nanopb={0}".format(plugin),
        "--nanopb_out={0}".format(directory),
        "--proto_path=.",
    ]
    if proto_include:
        command.append("--proto_path={0}".format(proto_include))
    command.extend(PROTO_FILES)

    # cwd is schema/ so that `import "control.proto"` resolves AND nanopb finds
    # each `<name>.options` beside its `.proto`. Running from the repository
    # root silently loses every bound - see the module docstring.
    completed = subprocess.run(
        command,
        cwd=schema_dir,
        capture_output=True,
        text=True,
        check=False,
        env=protoc_environment(interpreter),
    )
    if completed.returncode != 0:
        raise GeneratorError(
            "protoc failed:\n{0}".format((completed.stderr or completed.stdout).strip())
        )

    produced = {}
    for proto in PROTO_FILES:
        stem = proto[: -len(".proto")]
        for suffix in GENERATED_SUFFIXES:
            name = stem + suffix
            path = os.path.join(directory, name)
            if not os.path.exists(path):
                raise GeneratorError("the generator produced no {0}".format(name))
            with open(path, "r", encoding="utf-8") as handle:
                produced[name] = handle.read()
    return produced


def assert_nothing_allocates(produced):
    """Fail if any field compiled to a callback instead of a fixed array."""
    offenders = []
    for name, text in sorted(produced.items()):
        if not name.endswith(".pb.h"):
            continue
        count = text.count("pb_callback_t")
        if count:
            offenders.append("{0}: {1} pb_callback_t field(s)".format(name, count))
    if offenders:
        raise GeneratorError(
            "generated code is not allocation-free:\n    {0}\n"
            "    Every bytes, string and repeated field needs a max_size or max_count in "
            "the matching .options file. A field without one compiles to a callback, not a "
            "fixed array. Check that schema/<name>.options exists and that "
            "tools/check_proto_options.py passes.".format("\n    ".join(offenders))
        )


def read(path):
    if not os.path.exists(path):
        return None
    with open(path, "r", encoding="utf-8") as handle:
        return handle.read()


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("--schema-dir", default=DEFAULT_SCHEMA_DIR)
    parser.add_argument("--out-dir", default=DEFAULT_OUT_DIR)
    parser.add_argument(
        "--nanopb-root",
        default=os.environ.get("OBDUCK_NANOPB_ROOT"),
        help="a checkout of the nanopb tag versions.json pins",
    )
    parser.add_argument(
        "--check",
        action="store_true",
        help="write nothing; fail if any generated source on disk is stale (CI)",
    )
    parser.add_argument(
        "--where",
        action="store_true",
        help="print the protoc and generator this run would use, then stop",
    )
    parser.add_argument("--quiet", action="store_true")
    arguments = parser.parse_args(argv)

    try:
        protoc = find_protoc()
        plugin, proto_include = find_plugin(arguments.nanopb_root)
    except Unavailable as error:
        print("gen_nanopb: {0}".format(error), file=sys.stderr)
        return EXIT_UNAVAILABLE

    try:
        interpreter = python_with_protobuf()
        version = check_versions_agree(plugin, interpreter)

        if arguments.where:
            print("protoc       {0}".format(protoc))
            print("generator    {0}".format(plugin))
            print("version      {0}".format(version))
            print("interpreter  {0}".format(interpreter))
            return EXIT_OK

        with tempfile.TemporaryDirectory() as directory:
            produced = generate_into(
                directory, arguments.schema_dir, protoc, plugin, proto_include, interpreter
            )
        assert_nothing_allocates(produced)
    except GeneratorError as error:
        print("gen_nanopb: {0}".format(error), file=sys.stderr)
        return EXIT_FAILED

    if arguments.check:
        stale = [
            name
            for name, text in sorted(produced.items())
            if read(os.path.join(arguments.out_dir, name)) != text
        ]
        if stale:
            print(
                "gen_nanopb: stale generated sources (run tools/gen_nanopb.py):",
                file=sys.stderr,
            )
            for name in stale:
                print("    schema/generated/{0}".format(name), file=sys.stderr)
            return EXIT_STALE
        if not arguments.quiet:
            print("gen_nanopb: up to date; {0}, {1} file(s)".format(version, len(produced)))
        return EXIT_OK

    os.makedirs(arguments.out_dir, exist_ok=True)
    for name, text in sorted(produced.items()):
        with open(os.path.join(arguments.out_dir, name), "w", encoding="utf-8") as handle:
            handle.write(text)
        if not arguments.quiet:
            print("wrote        schema/generated/{0}".format(name))
    if not arguments.quiet:
        print("generator    {0}".format(version))
    return EXIT_OK


if __name__ == "__main__":
    sys.exit(main())
