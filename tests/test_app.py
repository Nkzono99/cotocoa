"""What App says about handlers before a run, and which frames it joins."""
from types import SimpleNamespace
import pytest
import cotocoa
from cotocoa.app import _Join


def frame(port, step, source='sim'):
    return SimpleNamespace(port=port, step=step, source=source)


def context_of(bcast=lambda x: x, **ports):
    """A Context whose program gets these ports."""
    return SimpleNamespace(ports=lambda: list(ports), comm=SimpleNamespace(bcast=bcast),
                           _incoming=lambda: [(port, kind, 2, range(0, 2**63)) for port, kind in ports.items()])


def test_mistakes_in_the_registration():
    app = cotocoa.App('viewer')
    with pytest.raises(TypeError, match='names of ports'):
        app.each()
    with pytest.raises(TypeError, match='names of ports'):
        app.each(lambda f: None)
    with pytest.raises(ValueError, match='port twice'):
        app.each('ex', 'ex')
    with pytest.raises(ValueError, match='port twice'):
        app.on('ex', 'ez', 'ex')
    with pytest.raises(TypeError, match='needs a class'):
        app.register('peak.png')
    with pytest.raises(ValueError, match='no method marked'):
        app.register(type('Nothing', (), {'add': lambda self, frame: None}))
    with pytest.raises(TypeError, match='Bare.add: on needs parentheses'):
        app.register(type('Bare', (), {'add': app.on(lambda self, frame: None)}))
    with pytest.raises(ValueError, match='stray, which is not registered'):
        def stray(frame): pass
        app.register(type('Stray', (), {'add': app.on(stray)(lambda self, step, value: None)}))
    with pytest.raises(ValueError, match='registered twice'):
        app.each('ex')(app.each('ex')(print))


def test_methods_of_parent_classes():
    app = cotocoa.App('viewer')

    class Parent:
        @app.on('a')
        def first(self, frame): pass

        @app.on('b')
        def second(self, frame): pass

        @app.on('c')
        @staticmethod
        def third(frame): pass

    class Child(Parent):
        def first(self, frame): pass

        @app.on('d')
        def second(self, frame): pass
        third = None

    assert app._methods(Parent) == [('first', ('a',)), ('second', ('b',)), ('third', ('c',))]
    assert app._methods(Child) == [('first', ('a',)), ('second', ('d',))]
    again = type('Again', (Child,), {'third': lambda self, frame: None, 'first': lambda self, frame: None})
    assert app._methods(again) == [('first', ('a',)), ('second', ('d',))]
    assert app._methods(type('Z', (Parent,), {'a': app.on('e')(lambda self, frame: None)}))[-1] == ('a', ('e',))


def test_frames_of_one_step():
    join = _Join(('a', 'b'))
    got = [join.add(frame(p, s)) for p, s in (('a', 0), ('b', 0), ('a', 1), ('a', 2), ('b', 2), ('b', 4), ('a', 4))]
    assert [f and [(m.port, m.step) for m in f] for f in got] == [None, [('a', 0), ('b', 0)], None, None, [('a', 2), ('b', 2)], None, [('a', 4), ('b', 4)]]
    assert not join.steps


def test_the_other_port_may_never_come():
    join = _Join(('a', 'b'))
    assert not any(join.add(frame('a', s)) for s in range(1000)) and len(join.steps) < 30
    assert join.add(frame('b', 999)) and not join.steps
    for s in range(1000, 1100):
        join.add(frame('a', s))
    with pytest.raises(RuntimeError, match='port b got step 1000 when 20 steps of a'):
        join.add(frame('b', 1000))


def test_a_trigger_may_be_known_much_later():
    """As many steps later as there are slots, and a step that the other port does not get waits for nothing."""
    join = _Join(('a', 'b'), [('a', 'stream', 64, range(0, 2**63)), ('b', 'stream', 2, range(5, 2**63, 10)), ('c', 'stream', 1000, range(1))])
    for s in range(660):
        assert not join.add(frame('a', s))
    assert len(join.steps) == 66 and join.add(frame('b', 5)) and len(join.steps) == 65
    for s in range(660, 700):
        assert not join.add(frame('a', s))
    with pytest.raises(RuntimeError, match='port b got step 15 when 68 steps of a'):
        join.add(frame('b', 15))


@pytest.mark.parametrize('mine, theirs, wrong', [
    (['a', 'b'], ['b', 'a'], True), (['a', 'b'], ['a', 'b'], False), (['12:00:01', 'b'], ['12:00:02', 'b'], False)])
def test_arguments_that_trade_places(mine, theirs, wrong):
    """As from a loop over a set, whose order is another one in each process."""
    def registered(arguments):
        app = cotocoa.App('viewer')
        for a in arguments:
            app.register(type('C', (), {'add': app.on('p')(lambda self, frame: None)}), a)
        return app
    sent = []
    registered(theirs)._check(context_of(lambda x: sent.append(x) or x, p='stream'))
    context = context_of(lambda x: sent[0], p='stream')
    if wrong:
        with pytest.raises(RuntimeError, match='in the same order'):
            registered(mine)._check(context)
    else:
        registered(mine)._check(context)


@pytest.mark.parametrize('second, reason', [
    (frame('a', 3), 'got step 3 after step 3'), (frame('a', 2), 'got step 2 after step 3'), (frame('b', 3, 'other'), 'different programs')])
def test_frames_that_cannot_be_joined(second, reason):
    join = _Join(('a', 'b'))
    join.add(frame('a', 3))
    with pytest.raises(RuntimeError, match=reason):
        join.add(second)


class Feedback:
    """A model that sees what the simulation sends."""
    @cotocoa.on('phi')
    def see(self, frame): pass

    @cotocoa.provide('e0')
    def field(self, now): return [0, 0, 0]


def test_who_provides_an_input():
    app = cotocoa.App('model')
    app.register(Feedback)

    @app.provide('b0')
    def b0(now): return [0, 0, 1]
    app._take_providers()
    assert app._methods(Feedback) == [('see', ('phi',)), ('field', ('e0',))] and app._functions == {b0: ('b0',)}
    app._check(context_of(phi='stream', e0='input', b0='input'))
    for ports, reason in (({'phi': 'input', 'e0': 'input', 'b0': 'input'}, 'phi is an input, whose value comes from'),
                          ({'phi': 'stream', 'e0': 'stream', 'b0': 'input'}, 'e0 is no input: use each or on'),
                          ({'phi': 'stream', 'e0': 'input'}, 'nothing is connected to b0'),
                          ({'phi': 'stream', 'e0': 'input', 'b0': 'input', 'top': 'input'}, 'no function or method takes top')):
        with pytest.raises(RuntimeError, match=reason):
            app._check(context_of(**ports))
    app.provide('e0')(lambda now: [1, 0, 0])
    app._take_providers()
    with pytest.raises(RuntimeError, match='several functions or methods provide e0'):
        app._check(context_of(phi='stream', e0='input', b0='input'))


def test_mistakes_with_provide():
    app = cotocoa.App('model')
    with pytest.raises(TypeError, match='needs the name of an input'):
        app.provide(lambda now: 0)
    with pytest.raises(ValueError, match='twice'):
        app.provide('b0')(app.provide('e0')(lambda now: 0))
        app._take_providers()
    app = cotocoa.App('model')
    app.provide('e0')(Feedback.field)
    with pytest.raises(RuntimeError, match='Feedback provides a value, but is not registered'):
        app._take_providers()
