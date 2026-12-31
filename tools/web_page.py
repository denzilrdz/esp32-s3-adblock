"""The dashboard, made from the readable sources in src/web/page/: the page (index.html
with page.css and two small scripts), its script (SCRIPT, joined into one file) and its
font. Used by the build pre-script (embed_page.py), the demo (build_demo.py) and the page
tests. Stdlib only.

Script and font are files of their own whose names change with their content. Browsers
keep them, so opening the page again only transfers the page itself.

index.html names what goes into it (`// head.js`, `/* page.css */`). Comments and white
space are taken out; names and code stay as written, so an error shown by the browser is
easy to find here.
"""

import base64
import gzip
import hashlib
import html.parser
import io
import pathlib
import re

PAGE = pathlib.Path(__file__).resolve().parent.parent / "src/web/page"
FONT = PAGE / "outfit.woff2"
HELP = PAGE.parent / "help"  # the page for people without the password: one document
# One scope, in this order.
SCRIPT = "ui data parts entry check home activity family help follow devices blocking settings main".split()

_WORD = re.compile(r"[\w$]")
# After one of these a slash starts a regular expression, not a division.
_BEFORE_REGEX = set("(,=:[!&|?{};+-*%<>~^") | {""}
_KEYWORDS_BEFORE_REGEX = re.compile(r"(?<![\w$.])(return|typeof|case|in|of|void)$")


def _quoted(text: str, i: int) -> int:
    """The end of the string literal that starts at i."""
    quote, i = text[i], i + 1
    while text[i] != quote:
        i += 2 if text[i] == "\\" else 1
    return i + 1


def _regex(text: str, i: int) -> int:
    """The end of the regular expression (without its flags) that starts at i."""
    i, in_class = i + 1, False
    while in_class or text[i] != "/":
        if text[i] == "\\":
            i += 1
        elif text[i] == "[":
            in_class = True
        elif text[i] == "]":
            in_class = False
        i += 1
    return i + 1


def _script(text: str, i: int, in_template: bool) -> tuple[str, int]:
    out: list[str] = []
    gap = False
    depth = 0

    def put(token: str) -> None:
        nonlocal gap
        # What the formatter puts before a closing bracket: the last comma of a list (not of [,] or
        # [a,,], where it counts) and the last semicolon of a block. A loop with an empty body there
        # would become a syntax error, which the tests find.
        if token in ")]}" and len(out) > 1:
            if out[-1] == "," and out[-2] not in "[,":
                out.pop()
            elif token == "}" and out[-1] == ";" and out[-2] not in "{;":
                out.pop()
        # A space only where two words, or + + and - -, would run together.
        if gap and out:
            a, b = out[-1][-1], token[0]
            if (_WORD.match(a) and _WORD.match(b)) or (a == b and a in "+-"):
                out.append(" ")
        out.append(token)
        gap = False

    while i < len(text):
        c = text[i]
        if c.isspace():
            gap, i = True, i + 1
        elif text.startswith("//", i):
            i = text.index("\n", i)
        elif text.startswith("/*", i):
            gap, i = True, text.index("*/", i) + 2
        elif c in "\"'":
            end = _quoted(text, i)
            put(text[i:end])
            i = end
        elif c == "`":
            token, i = "`", i + 1
            while text[i] != "`":
                if text.startswith("${", i):
                    code, i = _script(text, i + 2, True)
                    token += "${" + code + "}"
                else:
                    n = 2 if text[i] == "\\" else 1
                    token += text[i : i + n]
                    i += n
            put(token + "`")
            i += 1
        elif c == "/" and (
            (out[-1][-1] if out else "") in _BEFORE_REGEX
            or _KEYWORDS_BEFORE_REGEX.search("".join(out[-12:]))
        ):
            end = _regex(text, i)
            put(text[i:end])
            i = end
        elif c == "}" and in_template and depth == 0:
            return "".join(out), i + 1
        else:
            depth += (c == "{") - (c == "}")
            put(c)
            i += 1
    return "".join(out), i


def small_script(text: str) -> str:
    """Without comments, line ends and indentation. The sources end every statement with a
    semicolon (prettier), so no line end is needed; a missing one is a syntax error that
    test_web_pages.py finds."""
    return _script(text + "\n", 0, False)[0]


def small_style(text: str) -> str:
    text = re.sub(r'("[^"]*")|/\*.*?\*/', lambda m: m[1] or "", text, flags=re.S)
    return "".join(
        x if x.startswith('"') else _small_rules(x)
        for x in re.split(r'("[^"]*")', text)
    ).strip()


def _small_rules(text: str) -> str:
    text = re.sub(r"\s+", " ", text)
    # Not around ":" (".pan :focus" is a descendant) nor "+", "-", "*" (calc needs them).
    text = re.sub(r"\s*([{};,>])\s*", r"\1", text)
    text = re.sub(r"(?<=[;{])([\w-]+): ", r"\1:", text)  # a declaration, not a selector
    text = text.replace("( ", "(").replace(" )", ")")
    # 0.5 is .5. An unquoted url() or a string in single quotes with 0.5 in it would be
    # changed too: there is none. Strings in double quotes don't come here.
    text = re.sub(r"(?<![\w.])0(?=\.\d)", "", text)
    return text.replace(";}", "}")


def _pick(value: str, dark: bool) -> str:
    """A value with the one half of every light-dark(light, dark) in it."""
    while (at := value.find("light-dark(")) >= 0:
        depth, halves, i = 0, [""], at + len("light-dark(")
        while depth or value[i] != ")":
            depth += (value[i] == "(") - (value[i] == ")")
            if value[i] == "," and not depth:
                halves.append("")
            else:
                halves[-1] += value[i]
            i += 1
        value = value[:at] + halves[dark].strip() + value[i + 1 :]
    return value


def old_colours(css: str) -> str:
    """The rules with light-dark() once more, for browsers that don't know it (Safari and
    iOS before 17.5, Chrome before 123, Firefox before 120): dark, and light where it is
    chosen or, with "auto", where the device is light. :where() adds no weight, so the
    order of the rules decides as in the original. Takes and gives small_style() text.
    """
    rules, stack, text = [], [], ""
    for c in css:
        if c == "{":
            stack.append(text)
            text = ""
        elif c == "}":
            found = [x for x in text.split(";") if "light-dark(" in x]
            if found:
                rules.append((stack[:-1], stack[-1], found))
            stack.pop()
            text = ""
        elif c == ";" and not stack:
            text = ""
        else:
            text += c

    def block(dark: bool, theme: str) -> str:
        out = ""
        for outer, selector, found in rules:
            if any(x.startswith("@supports") for x in outer):
                continue  # for browsers that are newer than light-dark()
            names = [
                (
                    re.sub(r"^(:root|html)", rf"\1{theme}", s)
                    if s.startswith((":root", "html"))
                    else f"{theme} {s}".strip()
                )
                for s in re.split(r",(?![^(]*\))", selector)
            ]
            body = ";".join(_pick(x, dark) for x in found)
            rule = ",".join(names) + "{" + body + "}"
            for x in reversed(outer):
                rule = x + "{" + rule + "}"
            out += rule
        return out

    return (
        "@supports not (color:light-dark(#000,#fff)){"
        + block(True, "")
        + block(False, ":where([data-theme=light])")
        + "@media (prefers-color-scheme:light){"
        + block(False, ":where([data-theme=auto])")
        + "}}"
    )


def _read(name: str) -> str:
    return (PAGE / name).read_text(encoding="utf-8")


def _sha256(script: str) -> str:
    """As CSP and the integrity of a script element want it."""
    return base64.b64encode(hashlib.sha256(script.encode("utf-8")).digest()).decode()


def app_script() -> str:
    """The script of the page."""
    return small_script("\n".join(_read(name + ".js") for name in SCRIPT))


def dashboard() -> str:
    """The document that the firmware serves at /."""
    css = _read("page.css").replace("{{font}}", "/" + font_name(FONT.read_bytes()))
    text = re.sub(r">\s+<", "><", _read("index.html"))
    text = re.sub(r"\s+/>", ">", text)
    text = re.sub(r"\s*// (\w+\.js)\s*", lambda m: small_script(_read(m[1])), text)
    css = small_style(css)
    css += old_colours(css)
    text = re.sub(r"\s*/\* page\.css \*/\s*", lambda _: css, text)
    script = app_script()
    text = text.replace("{{app}}", "/" + script_name(script))
    return text.replace("{{sum}}", _sha256(script)).strip()


def help_page(name: str = "index.html") -> str:
    """The document at /help, with its style and script inside. "off.html": while the owner
    has not switched it on."""

    def read(file: str) -> str:
        return (HELP / file).read_text(encoding="utf-8")

    # Before the script and style, in which white space can matter, are put in.
    text = re.sub(r">\s+<", "><", read(name)).replace("// help.js", "{{js}}")
    text = re.sub(r"\s+", " ", text)
    text = re.sub(
        r"(<(?:meta|input)\b[^>]*?)\s*/>", r"\1>", text
    )  # not in the logo: SVG needs it
    text = re.sub(r" ?\{\{js\}\} ?", lambda _: small_script(read("help.js")), text)
    text = re.sub(
        r" ?/\* help\.css \*/ ?", lambda _: small_style(read("help.css")), text
    )
    return text.strip()


def compress(data: bytes) -> bytes:
    """gzip level 9 with no file name and mtime 0: same input, same bytes."""
    out = io.BytesIO()
    with gzip.GzipFile(
        filename="", mode="wb", compresslevel=9, fileobj=out, mtime=0
    ) as f:
        f.write(data)
    return out.getvalue()


class _InlineScripts(html.parser.HTMLParser):
    """Collects the text of every <script> without a src attribute."""

    def __init__(self) -> None:
        super().__init__(convert_charrefs=False)
        self.scripts: list[str] = []
        self._inside = False

    def handle_starttag(self, tag, attrs):
        if tag == "script" and not any(name == "src" for name, _ in attrs):
            self._inside = True
            self.scripts.append("")

    def handle_endtag(self, tag):
        if tag == "script":
            self._inside = False

    def handle_data(self, data):
        if self._inside:
            self.scripts[-1] += data


def inline_scripts(page: str) -> list[str]:
    """Inline scripts of a page, parsed as a browser would (not with a regex)."""
    p = _InlineScripts()
    p.feed(page)
    p.close()
    return p.scripts


def script_sources(page: str) -> str:
    """The CSP sources that allow exactly the inline scripts of this page."""
    return " ".join("'sha256-%s'" % _sha256(s) for s in inline_scripts(page))


def _versioned(name: str, data: bytes) -> str:
    """Changes with the content, so browsers may keep the file for a year."""
    return name % hashlib.sha256(data).hexdigest()[:10]


def font_name(font: bytes) -> str:
    return _versioned("f-%s.woff2", font)


def script_name(script: str) -> str:
    return _versioned("a-%s.js", script.encode("utf-8"))


def _array(name: str, data: bytes) -> str:
    rows = "".join(
        "    " + " ".join("0x%02x," % b for b in data[i : i + 16]) + "\n"
        for i in range(0, len(data), 16)
    )
    return "const uint8_t %s[] PROGMEM = {\n%s};\n" % (name, rows)


def header(page: str, script: str, font: bytes) -> str:
    return (
        "#pragma once\n"
        "// Generated from src/web/page/ by tools/embed_page.py: do not edit.\n"
        "#include <pgmspace.h>\n"
        "#include <stdint.h>\n\n"
        "namespace web {\n\n"
        'constexpr const char* kPageScriptSources = "%s";\n'
        'constexpr const char* kScriptPath = "/%s";\n'
        'constexpr const char* kFontPath = "/%s";\n'
        "%s%s%s\n"
        "}  // namespace web\n"
    ) % (
        script_sources(page),
        script_name(script),
        font_name(font),
        _array("kPageGz", compress(page.encode("utf-8"))),
        _array("kScriptGz", compress(script.encode("utf-8"))),
        _array("kFont", font),
    )


def help_header(page: str, off: str) -> str:
    return (
        "#pragma once\n"
        "// Generated from src/web/help/ by tools/embed_page.py: do not edit.\n"
        "#include <pgmspace.h>\n"
        "#include <stdint.h>\n\n"
        "namespace web {\n\n"
        'constexpr const char* kHelpScriptSources = "%s";\n'
        "%s%s\n"
        "}  // namespace web\n"
    ) % (
        script_sources(page),
        _array("kHelpGz", compress(page.encode("utf-8"))),
        _array("kHelpOffGz", compress(off.encode("utf-8"))),
    )


def write_header(path: pathlib.Path, page: str, script: str, font: bytes) -> None:
    write_changed(path, header(page, script, font))


def write_changed(path: pathlib.Path, text: str) -> None:
    """Rewrites the header only when it changes, so an unchanged page isn't rebuilt."""
    try:
        current = path.read_text(encoding="utf-8")
    except OSError:
        current = ""
    if current != text:
        path.write_text(text, encoding="utf-8")
