"""Tier 0: the published custom-mode blueprint parses as YAML with !input tags."""
import pytest

from conftest import REPO

pytestmark = pytest.mark.t0

BP = REPO / "deploy/ha/blueprints/symfonisk_custom_glide.yaml"


def test_custom_blueprint_parses_with_input_tags():
    yaml = pytest.importorskip("yaml")

    class L(yaml.SafeLoader):
        pass

    L.add_constructor("!input", lambda l, n: ("!input", l.construct_scalar(n)))
    doc = yaml.load(BP.read_text(), Loader=L)
    inputs = set(doc["blueprint"]["input"])
    used = {v[1] for v in _walk(doc) if isinstance(v, tuple) and v[0] == "!input"}
    assert used and used <= inputs, f"!input refs not declared: {used - inputs}"
    assert {t["id"] for t in doc["triggers"]} == {"rot", "ct"}


def _walk(x):
    if isinstance(x, dict):
        for v in x.values():
            yield from _walk(v)
    elif isinstance(x, list):
        for v in x:
            yield from _walk(v)
    else:
        yield x
