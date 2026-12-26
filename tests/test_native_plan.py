"""The C reader accepts what the configuration produces and explains what it does not."""
from pathlib import Path
import subprocess
import sys

import pytest

from cotocoa.config import load_config

sys.path.insert(0, str(Path(__file__).parent))
import export_cases  # noqa: E402

checker = Path(__file__).resolve().parents[1]/'build/tests/plancheck'
pytestmark = pytest.mark.skipif(not checker.exists(), reason='build native plancheck first')
PLAN = load_config({'programs': {'sim': {'ranks': 2}, 'viewer': {}}, 'connections': export_cases.connections()}).text()
SMALL = 'COTOCOA_PLAN 1\nprogram a\nprogram b 4 2\nconnection c\nfrom a x\nto b x\n'


def check(tmp_path, text):
    path = tmp_path/'native.plan'
    path.write_text(text)
    return subprocess.run([str(checker), str(path)], capture_output=True, text=True)


def test_every_extraction_is_read(tmp_path):
    result = check(tmp_path, PLAN)
    assert result.returncode == 0, result.stderr
    assert f'connections={len(export_cases.CASES)}' in result.stdout
    assert check(tmp_path, SMALL+'task\nslots 3\n').returncode == 0


@pytest.mark.parametrize('text,reason', [
    ('', 'not a CoToCoA plan'), ('COTOCOA_PLAN 2\n', 'line 1'), ('COTOCOA_PLAN 1\nprogram a\n', 'no connection'),
    (PLAN+'junk\n', 'invalid line'), (PLAN+'every 0\n', 'invalid line'), (PLAN+'every 99999999999999999999\n', 'invalid line'),
    (PLAN+'select w nan\n', 'invalid line'), (PLAN+'select x 1 2\nselect x 1 2\n', 'invalid line'),
    (PLAN+'program sim\n', 'invalid line'), (PLAN+'connection all\nfrom sim phi\nto viewer q\n', 'same name'),
    (SMALL, 'several groups'), (SMALL+'task\nevery 2\n', 'as it was submitted'),
    (SMALL.replace('4 2', '4 3')+'task\n', 'multiple of the group size'), (SMALL.replace('from a x\n', '')+'task\n', 'needs `from` and `to`'),
    (SMALL.replace('4 2', '')+'latest\nslots 1\n', 'latest needs at least two slots'),
    (SMALL.replace('4 2', '')+'trigger x max above 1\nslots 1\n', 'trigger needs at least two slots'), (SMALL.replace('4 2', '')+'point 1 2\npoint 1\n', 'invalid line'),
    (SMALL.replace('4 2', '')+'point 1\nselect x 1\n', 'points cannot be combined'),
    (SMALL.replace('4 2', '')+'reduce max x y z\nreduce max x y z\n', 'invalid line'),
    (SMALL.replace('4 2', '')+'columns a b\ncolumns a b\n', 'invalid line'),
    (SMALL.replace('4 2', '')+'start 5\nstop 4\n', 'stop is before start'),
    (SMALL.replace('4 2', '')+'trigger_select x 1\n', 'needs a trigger'), ('x'*5000, 'line too long'),
])
def test_errors_are_explained(tmp_path, text, reason):
    result = check(tmp_path, text)
    assert result.returncode == 1 and reason in result.stderr, result.stderr
