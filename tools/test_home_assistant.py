"""docs/HOME_ASSISTANT.md against what the board answers. test/test_metrics proves that metrics.inc
and summary.inc are the board's answers; here the examples in the guide are read with them.
"""

import json
import pathlib
import re
import unittest

ROOT = pathlib.Path(__file__).resolve().parent.parent
GUIDE = (ROOT / "docs/HOME_ASSISTANT.md").read_text(encoding="utf-8")
README_ANCHOR = "health-check-for-monitoring"


def answer(name: str) -> str:
    text = (ROOT / "test/test_metrics" / name).read_text(encoding="utf-8")
    return re.fullmatch(r'R"TEXT\(\n(.*)\)TEXT"\n', text, re.S).group(1)


def example(name: str) -> str:
    found = re.findall(
        rf"<!-- file: {re.escape(name)} -->\n+```yaml\n(.*?)```", GUIDE, re.S
    )
    assert len(found) == 1, name
    return found[0]


def scalar(text: str):
    if text.startswith("["):
        return [scalar(x.strip()) for x in text[1:-1].split(",")]
    if text.startswith('"'):
        assert text.endswith('"') and "\\" not in text, text
        return text[1:-1]
    # Anything else that YAML reads in its own way would need quotes.
    assert text and not re.search(r": |:$| #|^[&*|>%@`{'-]", text), text
    return int(text) if text.isdigit() else text


def parse_yaml(text: str):
    """The part of YAML that the guide uses: maps, lists, plain and "quoted" values. There is no
    YAML in the standard library; anything else fails here."""
    lines = []
    for line in text.splitlines():
        indent = len(line) - len(line.lstrip(" "))
        lines.append([indent, line.strip()])

    def block(at: int, indent: int):
        assert lines[at][0] == indent, lines[at]
        is_list = lines[at][1].startswith("- ")
        out = [] if is_list else {}
        while at < len(lines) and lines[at][0] == indent:
            text = lines[at][1]
            assert text.startswith("- ") == is_list, text
            if is_list:  # "- key: value" is a map that begins two columns further in
                lines[at] = [indent + 2, text[2:]]
                value, at = block(at, indent + 2)
                out.append(value)
                continue
            key, value = re.fullmatch(r"([\w%]+):(?: (.*))?", text).groups()
            assert key not in out, f"twice: {key}"
            at += 1
            if value is None:
                out[key], at = block(at, lines[at][0])
            else:
                out[key] = scalar(value)
        assert at == len(lines) or lines[at][0] < indent, lines[at]
        return out, at

    value, end = block(0, 0)
    assert end == len(lines)
    return value


def paths(value: dict, before: str = "") -> set:
    out = set()
    for key, v in value.items():
        out.add(before + key)
        if isinstance(v, dict):
            out |= paths(v, before + key + ".")
    return out


class MetricsTest(unittest.TestCase):
    """GET /metrics in the text format 0.0.4 of Prometheus."""

    LABEL = r'[a-z_]+="(?:[^"\\\n]|\\["\\n])*"'
    SAMPLE = re.compile(
        rf"(adblock_[a-z_]+)(\{{{LABEL}(?:,{LABEL})*\}})? (-?\d+(?:\.\d+)?(?:e[+-]\d+)?)"
    )

    def test_format(self):
        text = answer("metrics.inc")
        self.assertTrue(text.endswith("\n"))
        types, helps, series, now = {}, set(), set(), None
        for line in text.splitlines():
            if m := re.fullmatch(r"# HELP (\w+) \S.*[^ ]", line):
                now = m[1]
                self.assertNotIn(now, helps)
                helps.add(now)
            elif m := re.fullmatch(r"# TYPE (\w+) (counter|gauge)", line):
                self.assertEqual(m[1], now)
                types[now] = m[2]
            else:
                m = self.SAMPLE.fullmatch(line)
                self.assertIsNotNone(m, line)
                self.assertEqual(m[1], now)  # the lines of a metric are together
                self.assertNotIn((m[1], m[2]), series)
                series.add((m[1], m[2]))
                if types[now] == "counter":
                    self.assertRegex(m[3], r"^\d+$")
        self.assertEqual(set(types), helps)
        self.assertEqual({name for name, _ in series}, helps)

    def test_expressions_use_metrics_that_exist(self):
        names = set(re.findall(r"^# TYPE (\w+)", answer("metrics.inc"), re.M))
        used = set(re.findall(r"\badblock_[a-z_]+\w", GUIDE)) - {"adblock_key"}
        ids = set(re.findall(r"unique_id: (\w+)", GUIDE))
        self.assertGreater(len(used & names), 4)
        self.assertEqual(used - ids - names, set())


class GuideTest(unittest.TestCase):
    summary = json.loads(answer("summary.inc"))

    def test_home_assistant(self):
        (rest,) = parse_yaml(example("configuration.yaml"))["rest"]
        self.assertEqual(rest["resource"], "http://192.168.1.2/api/summary")
        secret = rest["headers"]["Authorization"]
        self.assertEqual(secret, "!secret adblock_key")
        key = parse_yaml(example("secrets.yaml"))["adblock_key"]
        self.assertRegex(key, r"^Bearer ab_[0-9a-f]{40}$")
        self.assertGreaterEqual(rest["scan_interval"], 15)

        entities = rest["sensor"] + rest["binary_sensor"]
        self.assertEqual(len({e["unique_id"] for e in entities}), len(entities))
        for e in entities:
            for text in (e["value_template"], e.get("availability", "")):
                used = re.findall(r"value_json\.([\w.]+)", text)
                self.assertTrue(used or not text, text)
                self.assertEqual(set(used) - paths(self.summary), set(), text)
            # What can be null has to say when it is there.
            for field in ("today", "answerMs", "blocklist.updated", "tempC"):
                if f"value_json.{field}" in e["value_template"]:
                    self.assertIn(f"value_json.{field}", e["availability"])

    def test_prometheus(self):
        (job,) = parse_yaml(example("prometheus.yml"))["scrape_configs"]
        self.assertEqual(
            set(job),
            {"job_name", "scrape_interval", "authorization", "static_configs"},
        )  # the path is /metrics and the type Bearer unless something else is said
        self.assertEqual(set(job["authorization"]), {"credentials_file"})
        self.assertEqual(job["static_configs"], [{"targets": ["192.168.1.2"]}])
        (group,) = parse_yaml(example("adblock.rules.yml"))["groups"]
        self.assertEqual(
            group["rules"][0]["expr"], f'up{{job="{job["job_name"]}"}} == 0'
        )

    def test_every_field_is_explained(self):
        table = GUIDE[GUIDE.index("| Field ") :]
        table = table[: table.index("\n\n")]
        named, before = set(), ""
        for name in re.findall(r"`([\w.]+)`", re.sub(r"\|[^|]*\|\n", "|\n", table)):
            if name.startswith("."):
                name = before + name
            before = name.rpartition(".")[0]
            named |= {name, before} - {""}
        self.assertEqual(named, paths(self.summary))

    def test_links_and_key(self):
        readme = (ROOT / "README.md").read_text(encoding="utf-8")
        self.assertIn("\n### Health check for monitoring\n", readme)
        self.assertIn(f"README.md#{README_ANCHOR}", GUIDE)
        header = (ROOT / "lib/core/auth/read_key.h").read_text(encoding="utf-8")
        self.assertIn("kLength = 3 + 40;", header)
        server = (ROOT / "src/web/dashboard.cpp").read_text(encoding="utf-8")
        for text in (
            "login required",
            "wrong key",
            "too many wrong keys",
            "unknown Host header",
        ):
            self.assertIn(text, GUIDE)
            self.assertIn(f'"{text}', server)


if __name__ == "__main__":
    unittest.main()
