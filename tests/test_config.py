import copy
import subprocess
import sys

import pytest
import yaml

from cotocoa.config import ConfigError, commands, load_config


@pytest.fixture
def config():
    return {"programs": {
        "producer": {"command": ["/bin/true"], "ranks": 2},
        "consumer": {"command": ["/bin/true"], "ranks": 2}},
        "connections": [{"from": "producer.field", "to": "consumer.field"}]}


def write(tmp_path, config):
    path = tmp_path / "coupling.yaml"
    path.write_text(yaml.safe_dump(config))
    return path


def test_smallest_configuration(tmp_path, config):
    plan = load_config(write(tmp_path, config))
    assert plan.ranks == 4
    assert plan.producers == ("producer",) and plan.consumers == ("consumer",)
    assert plan.text() == ("COTOCOA_PLAN 1\ntimeout 0.0\nprogram producer 2\nprogram consumer 2\n"
                           "connection field\nfrom producer field\nto consumer field\nslots 2\n")
    assert commands(plan) == [(2, ["/bin/true"]), (2, ["/bin/true"])]
    assert load_config(config).text() == plan.text()


def test_extraction_becomes_plan_lines(config):
    config["connections"][0].update({
        "name": "slice", "delivery": "latest", "every": 100, "start": -5, "stop": 10**12, "dtype": "float32",
        "selection": {"x": [0, 128], "y": [0, 128, 2], "z": 64}, "reduce": {"op": "max", "over": ["y"]},
        "units": "arbitrary units", "axes": ["x"],
        "trigger": "mean(rho,x=-1)<1e-30 or not\n  (2 < max(rho, z=[0, 4]) and min(phi) >= -3)"})
    assert load_config(config).text().split("connection ")[1].splitlines() == [
        "slice", "from producer field", "to consumer field", "latest", "slots 2", "axes x", "units arbitrary units",
        "every 100", "start -5", "stop 1000000000000", "dtype float32", "select x 0 128", "select y 0 128 2", "select z 64",
        "reduce max y", "trigger (mean(rho, x=-1) < 1e-30 or not (2 < max(rho, z=[0, 4]) and min(phi) >= -3))"]


def test_mistakes_with_an_explanation(config):
    c = config["connections"][0]
    c["selection"] = {"x": [0, "1e30"]}   # what YAML makes of 1e30
    with pytest.raises(ConfigError, match=r"write it with a point and a sign, such as 1.0e\+30"):
        load_config(config)
    del c["selection"]
    c.update(buffer_slots=1, trigger="max(phi) > 1")
    with pytest.raises(ConfigError, match="trigger requires at least two buffer_slots"):
        load_config(config)
    del c["trigger"]
    c["stop"] = -1
    with pytest.raises(ConfigError, match="stop is before start, which is 0"):
        load_config(config)


def test_line_and_points(config):
    c = config["connections"][0]
    c["line"] = {"from": [0, 0, 5], "to": [4, 2, 5], "count": 3}
    assert "point 0.0 0.0 5.0\npoint 2.0 1.0 5.0\npoint 4.0 2.0 5.0\n" in load_config(config).text()
    c["points"] = [[1, 2, 3]]
    with pytest.raises(ConfigError, match="either points or line"):
        load_config(config)


@pytest.mark.parametrize("key,value", [
    ("delivery", "newest"), ("dtype", "float16"), ("buffer_slots", 4095), ("buffer_slots", True), ("every", 0),
    ("axes", ["x", "x", "z"]), ("units", "V\ninjected"), ("from", "missing.field"), ("to", "producer.field"),
    ("typo", 1), ("selection", {"x": [1]}), ("selection", {"x": [1, 2, 0]}), ("selection", {"x": True}),
    ("selection", {"x y": 1}), ("selection", {"x": float("nan")}), ("selection", [1, 2]), ("reduce", "median"),
    ("points", [[1, 2], [1]]), ("points", []), ("line", {"from": [0], "to": [1], "count": 1}), ("columns", ["x", "x"]),
    ("trigger", {"field": "phi", "reduce": "max", "above": 1}), ("trigger", "phi > 1"), ("trigger", "max(phi, x=[1]) > 1"), ("selection", "max(x) > 1"),
])
def test_invalid_connection_rejected(config, key, value):
    config["connections"][0][key] = value
    with pytest.raises(ConfigError):
        load_config(config)


@pytest.mark.parametrize("key", ["shape", "global_shape", "mode", "distribution"])
def test_settings_of_schema_1_are_explained(config, key):
    config["connections"][0][key] = [3]
    with pytest.raises(ConfigError, match=f"{key} no longer exists.*remove it"):
        load_config(config)
    with pytest.raises(ConfigError, match="expected 2"):
        load_config(dict(config, schema=1))


def test_duplicate_settings_rejected(tmp_path):
    path = tmp_path / "duplicate.yaml"
    path.write_text("schema: 2\nschema: 2\n")
    with pytest.raises(ConfigError, match="duplicate"):
        load_config(path)


def test_only_run_needs_commands(tmp_path, config):
    config["programs"]["producer"] = None
    plan = load_config(write(tmp_path, config))
    assert plan.ranks is None and "program producer\n" in plan.text()
    with pytest.raises(ConfigError, match="needs command and ranks"):
        commands(plan)
    config["programs"]["producer"] = {"command": ["./missing"], "ranks": 1}
    with pytest.raises(ConfigError, match="not executable"):
        commands(load_config(write(tmp_path, config)))


def test_names_are_made_unique(config):
    config["connections"] *= 2
    config["connections"].append({"from": "producer.other", "to": "consumer.field"})
    assert [c["name"] for c in load_config(config).connections] == ["field", "field_2", "field_3"]
    config["connections"] = [{**c, "name": "same"} for c in config["connections"]]
    with pytest.raises(ConfigError, match="duplicate connection"):
        load_config(config)


def test_import_and_check_do_not_initialize_mpi(tmp_path, config):
    path = write(tmp_path, config)
    code = ("import sys; import cotocoa; from cotocoa.cli import main; "
            f"assert main(['check', {str(path)!r}]) == 0; "
            "assert 'mpi4py.MPI' not in sys.modules")
    result = subprocess.run([sys.executable, "-c", code], capture_output=True, text=True)
    assert result.returncode == 0, result.stderr


def test_plan_writes_the_text(tmp_path, config):
    from cotocoa.cli import main
    output = tmp_path / "cotocoa.plan"
    path = write(tmp_path, config)
    assert main(["plan", str(path), "--output", str(output)]) == 0
    assert output.read_text() == load_config(path).text()


def test_fanout_and_roles(config):
    config["programs"]["other"] = {"command": ["/bin/true"], "ranks": 1}
    config["connections"].append({"from": "producer.field", "to": "other.field"})
    plan = load_config(config)
    assert plan.consumers == ("consumer", "other") and plan.ranks == 5
    config["connections"].append({"from": "other.back", "to": "producer.back"})
    with pytest.raises(ConfigError, match="both send and receive"):
        load_config(config)
    config["connections"] = config["connections"][:1]
    with pytest.raises(ConfigError, match="without a connection"):
        load_config(config)


def test_task_groups(config):
    c = config["connections"][0]
    c["kind"] = "task"
    config["programs"]["consumer"]["group_size"] = 1
    assert "program consumer 2 1\n" in load_config(config).text()
    with pytest.raises(ConfigError, match="as it was submitted"):
        load_config(dict(config, connections=[dict(c, every=2)]))
    with pytest.raises(ConfigError, match="one destination"):
        load_config(dict(config, connections=[c, copy.deepcopy(c)]))
    c["kind"] = "stream"
    with pytest.raises(ConfigError, match="several groups"):
        load_config(config)


def test_inputs(config):
    """The connection reads in the direction of the value; the program that takes it asks, and so is the one that sends."""
    data = {'programs': {'sim': {}, 'model': {}}, 'connections': [
        {'from': 'sim.phi', 'to': 'model.phi'}, {'from': 'model.e0', 'to': 'sim.e0', 'kind': 'input', 'every': 10, 'ahead': 20}]}
    plan = load_config(data)
    assert (plan.producers, plan.consumers) == (('sim',), ('model',))
    assert plan.text().endswith('connection e0\nfrom model e0\nto sim e0\ninput\nevery 10\nahead 20\n')
    part = {**data['connections'][1], 'selection': {'x': [10, -1], 'z': 16}}
    assert load_config({**data, 'connections': [data['connections'][0], part]}).text() == plan.text()+'select x 10 -1\nselect z 16\n'
    for settings, reason in (
            ({'selection': 'x > 1'}, 'e0.selection must map axis names'), ({'selection': [1]}, 'e0.selection must map axis names'),
            *(({'selection': {'x': x}}, 'e0.selection.x must be .* without a stride') for x in ([1, 9, 2], [1, 9, 1], 1.5, [1, 2.5], [1], True, float('nan'))),
            ({'selection': {'x': '1'}}, 'e0.selection.x must be'), ({'ahead': -1}, 'ahead must be an integer from 0 to 4000'), ({'every': 0}, 'every must be'), ({'start': 3}, "unknown=\\['start'\\]"),
            ({'from': 'other.e0'}, 'unknown program'), ({'kind': 'stream', 'every': 1}, 'cannot both send and receive|unknown')):
        entry = {**data['connections'][1], **settings}
        with pytest.raises(ConfigError, match=reason):
            load_config({**data, 'connections': [data['connections'][0], entry]})
    with pytest.raises(ConfigError, match='sim.e0: an input has one source'):
        load_config({**data, 'connections': [*data['connections'], {**data['connections'][1], 'from': 'model.other', 'name': 'b'}]})
    with pytest.raises(ConfigError, match='The one that takes an input counts as sending'):
        load_config({**data, 'connections': [data['connections'][1], {'from': 'model.x', 'to': 'sim.x'}]})
