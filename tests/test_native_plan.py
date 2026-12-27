"""The C reader accepts what the configuration produces and explains what it does not."""
from pathlib import Path
import subprocess
import sys

import pytest

from cotocoa.config import ConfigError, load_config

sys.path.insert(0, str(Path(__file__).parent))
import export_cases  # noqa: E402

checker = Path(__file__).resolve().parents[1]/'build/tests/plancheck'
pytestmark = pytest.mark.skipif(not checker.exists(), reason='build native plancheck first')
PLAN = load_config({'programs': {'sim': {'ranks': 2}, 'viewer': {}}, 'connections': export_cases.connections()}).text()
SMALL = 'COTOCOA_PLAN 1\nprogram a\nprogram b 4 2\nconnection c\nfrom a x\nto b x\n'
INPUT = 'COTOCOA_PLAN 1\nprogram a\nprogram b\nconnection c\nfrom a x\nto b y\ninput\nevery 3\nahead 7\n'


def check(tmp_path, text):
    path = tmp_path/'native.plan'
    path.write_text(text)
    return subprocess.run([str(checker), str(path)], capture_output=True, text=True)


def test_every_extraction_is_read(tmp_path):
    result = check(tmp_path, PLAN)
    assert result.returncode == 0, result.stderr
    assert f'connections={len(export_cases.CASES)}' in result.stdout
    assert check(tmp_path, SMALL+'task\nslots 3\n').returncode == 0
    assert check(tmp_path, INPUT+'select x 1 5\nselect z -1\nconnection d\nfrom b phi\nto a phi\n').returncode == 0


@pytest.mark.parametrize('text,reason', [
    ('', 'not a CoToCoA plan'), ('COTOCOA_PLAN 2\n', 'line 1'), ('COTOCOA_PLAN 1\nprogram a\n', 'no connection'),
    (PLAN+'junk\n', 'invalid line'), (PLAN+'every 0\n', 'invalid line'), (PLAN+'every 99999999999999999999\n', 'invalid line'),
    (PLAN+'select w nan\n', 'invalid line'), (PLAN+'select x 1 2\nselect x 1 2\n', 'invalid line'),
    (PLAN+'program sim\n', 'invalid line'), (PLAN+'connection all\nfrom sim phi\nto viewer q\n', 'same name'),
    (SMALL, 'several groups'), (SMALL+'task\nevery 2\n', 'as it was submitted'),
    (SMALL.replace('4 2', '4 3')+'task\n', 'multiple of the group size'), (SMALL.replace('from a x\n', '')+'task\n', 'needs `from` and `to`'),
    (SMALL.replace('4 2', '')+'latest\nslots 1\n', 'latest needs at least two slots'),
    (SMALL.replace('4 2', '')+'trigger max(x) > 1\nslots 1\n', 'trigger needs at least two slots'), (SMALL.replace('4 2', '')+'point 1 2\npoint 1\n', 'invalid line'),
    (SMALL.replace('4 2', '')+'point 1\nselect x 1\n', 'points cannot be combined'),
    (SMALL.replace('4 2', '')+'reduce max x y z\nreduce max x y z\n', 'invalid line'),
    (SMALL.replace('4 2', '')+'columns a b\ncolumns a b\n', 'invalid line'),
    (SMALL.replace('4 2', '')+'start 5\nstop 4\n', 'stop is before start'),
    (SMALL.replace('4 2', '')+'where x > 1\nwhere x > 1\n', 'given twice'), (SMALL.replace('4 2', '')+'  where  x > 1\n  trigger max(x) > 1\npoint 1\n', 'points cannot be combined'), (SMALL.replace('4 2', '')+'point 1\nwhere x > 1\n', 'points cannot be combined'),
    (SMALL+'ahead 1\n', 'ahead is for an input'), (INPUT+'start 1\n', 'no option but every, ahead and a selection'), (INPUT+'latest\n', 'no option but every, ahead and a selection'),
    (INPUT+'where x > 1\n', 'no option but every, ahead and a selection'), (INPUT+'select x 1 5 2\n', 'without a stride'), (INPUT+'select x 1.5\n', 'takes a grid point'), (INPUT+'select x 1 2.5\n', 'takes a grid point'),
    (INPUT+'ahead 4001\n', 'invalid line'), (INPUT+'connection d\nfrom a z\nto b y\ninput\n', 'an input has one source'),
    (INPUT+'connection d\nfrom a z\nto b z\n', 'cannot both send and receive'),
    ('x'*5000, 'line too long'),
])
def test_errors_are_explained(tmp_path, text, reason):
    result = check(tmp_path, text)
    assert result.returncode == 1 and reason in result.stderr, result.stderr


@pytest.mark.parametrize('trigger', [False, True])
def test_conditions(tmp_path, trigger):
    """The reader in C, which gets the text of a parameter file as it is, and the one in Python take the same."""
    good = ['{a} > 2', '2<{a}', '1 <= {a} < 5', 'not {a} == 1', 'not not {a} != 1', '(({a} > 1))', '{a} > 1 and {b} < -2.5 or not ({a} > +3. or {b} >= .5e-3)',
            ' or '.join(['{a} > 1']*64), ' and '.join(['not {a} != 1']*64), ' or '.join(['1 < {a} < 2']*32), 'not '*100+'{a} > 1', ' and '.join(['{a} > 1 ']*20)]
    bad = ['', '{a}', '2', '{a} > ', '> 2', '{a} = 2', '{a} > 2 and', '({a} > 2', '{a} > 2)', '{a} > {b}', '1 < 2', '1 < {a} != 3', '1 < {a} < 2 < 3',
           '{a} > 2 {b} > 2', '{a} > inf', '{a} > nan', '{a} > 1e999', 'not', 'and > 2', '{a} >> 2', '{a} > 2 or or {b} > 2', '{a} > 2; {b} > 2', '{a} > 1j',
           '{a} > True', '{a} + 1 > 2', '{a} is 2', '{a} > "2"', '{a} > 2 # and {b} > 2', '{a} > 2\n#\nand {b} > 2', '{a} > 0x10', '{a} > 1_000', '1e999 {a} > 2',
           '{a} > '+'9'*400, '{a} > 2 and \uff58 > 2', '{a} > 2 \\ and {b} > 2']
    if trigger:
        good += ['max(rho, z=[0, 4]) > 3', 'mean( rho , x = 3 , y=[-4,-1, 2] ) > 3']
        bad += ['x > 2', 'median(x) > 2', 'max() > 2', 'max(x, 3) > 2', 'max(x, z=[1]) > 2', 'max(x, z=[1, 2, 0]) > 2', 'max(x, z=(1, 2)) > 2',
                'max(x, z=1, z=2) > 2', 'max(x, a=1, b=2, c=3, d=4) > 2', 'max(x, **y) > 2', 'max(max(x)) > 2', 'max(x > 2']
    else:
        bad += ['max(x) > 2']
    a, b, key, word = ('max(x)', 'min(y)', 'trigger', 'trigger') if trigger else ('x', 'y1_', 'selection', 'where')
    config = {'programs': {'a': {}, 'b': {}}, 'connections': [{'from': 'a.x', 'to': 'b.x'}]}
    small = SMALL.replace('4 2', '')
    for text in good+bad:
        text = text.format(a=a, b=b)
        native = check(tmp_path, f'{small}{word} {text}\n'.replace('\n#\n', ' # '))
        config['connections'][0][key] = text
        try:
            plan = load_config(config).text()
        except ConfigError as exc:
            assert text not in [g.format(a=a, b=b) for g in good], (text, exc)
            assert native.returncode == 1 and ('not a selection such as' in native.stderr or 'not a condition such as' in native.stderr), (text, native)
        else:
            assert native.returncode == 0 and text not in [g.format(a=a, b=b) for g in bad], (text, native.stderr)
            assert check(tmp_path, plan).returncode == 0, plan
    limits = [(' or '.join([f'{a} > 1']*65), 'comparisons'), (' or '.join([f'1 < {a} < 2']*33), 'comparisons')]
    if trigger:
        limits.append((' or '.join(f'max(x, z={i}) > 1' for i in range(17)), 'different quantities'))
    for text, reason in limits:
        assert reason in check(tmp_path, f'{small}{word} {text}\n').stderr
        config['connections'][0][key] = text
        with pytest.raises(ConfigError, match=reason):
            load_config(config)
    deep = check(tmp_path, f'{small}{word} '+'('*200+f'{a} > 1'+')'*200+'\n')
    assert deep.returncode == 1 and 'parentheses' in deep.stderr
