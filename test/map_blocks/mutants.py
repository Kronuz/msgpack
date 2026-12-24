#!/usr/bin/env python3
"""The map blocks' ownership mutants (docs/mechanisms/map-blocks.md, "Ownership rules"): each breaks one rule,
and the test the table names for it must fail on a CHECK line.

usage: test/map_blocks/mutants.py REPO NAME   applies mutant NAME to REPO's headers in place
       test/map_blocks/mutants.py --list      names each mutant, its rule and the test that kills it"""
import sys

MUTANTS = {
    # name: (rule, killed by, file, old, new)
    'own-place-owns': (1, 'msgpack_alloc', 'msgpack_class.h',
        'return std::shared_ptr<Body>(std::shared_ptr<Body>(), b.get());   // its own place',
        'return _leave(std::move(b));   // its own place'),
    'holds-own-block': (2, 'msgpack_alloc, msgpack_lifetime', 'msgpack_class.h',
        'auto head = home->head->weak_from_this().lock();',
        'auto head = home->weak_from_this().lock();'),
    'erase-ignores-away': (3, 'msgpack_alloc, msgpack_lifetime', 'msgpack_class.h',
        'if (s.away.fetch_or(Block::KEPT_BIT, std::memory_order_acq_rel) == 0) {',
        'if ((s.away.fetch_or(Block::KEPT_BIT, std::memory_order_acq_rel), true)) {'),
    'inside-holds': (4, 'msgpack_alloc', 'msgpack_class.h',
        '\tif (_owned_by(b)) {',
        '\tif (false && _owned_by(b)) {'),
    'walk-skips-holds': (4, 'msgpack_alloc', 'msgpack_class.h',
        '\t\tif (h._body->_home) {\n\t\t\tchains.push_back(h._body->_home->head);\n\t\t} else {',
        '\t\tif (h._body->_home) {\n\t\t} else {'),
    'root-skips-walk': (4, 'msgpack_alloc', 'msgpack_class.h',
        '\tif (_owned_by(b)) {',
        '\tif (b->_home && _owned_by(b)) {'),
    'inside-links': (5, 'msgpack_alloc, msgpack_lifetime', 'msgpack_class.h',
        '\tif (_owned_by(b)) {',
        '\tif (b->_home && _owned_by(b)) {\n\t\treturn std::shared_ptr<Body>(std::shared_ptr<Body>(), b.get());   // the removed link\n\t}\n\tif (_owned_by(b)) {'),
    'drop-keeps-live': (6, 'msgpack_alloc', 'msgpack_class.h',
        'if (b->state[i] == Block::LIVE && s.away.load(std::memory_order_acquire) == 0) {',
        'if (false && s.away.load(std::memory_order_acquire) == 0) {'),
    'drop-keeps-parents': (6, 'msgpack_alloc', 'msgpack_class.h',
        '\t\t\t\t\ts.key._parent.reset();\n\t\t\t\t\ts.value._parent.reset();\n',
        ''),
    'no-anchor': (7, 'msgpack_alloc', 'msgpack_init.h',
        'const auto& parent = _body->_home ? _body->_anchor : _body;',
        'const auto parent = _link(_body);'),
    'erase-keeps-stored': (8, 'msgpack_alloc', 'msgpack_class.h',
        '\ts.release_stored();\n',
        ''),
    'kept-shares-objects': (10, 'msgpack_alloc, msgpack_lifetime', 'msgpack_class.h',
        '\t\tblock->state[i] = Block::KEPT;\n\t\ts.detach();\n',
        '\t\tblock->state[i] = Block::KEPT;\n'),
    'no-reclaim': (9, 'msgpack_alloc', 'msgpack_class.h',
        '\t_reclaim();\n\tauto& chain = *_first;',
        '\tauto& chain = *_first;'),
    'oom-gives-count-back': (11, 'msgpack_alloc', 'msgpack_class.h',
        '\t\thome->slot(i).away.fetch_add(1, std::memory_order_relaxed);\n\t\treturn std::shared_ptr<Body>(std::move(head), b.get());',
        '\t\treturn std::shared_ptr<Body>(std::move(head), b.get());'),
}

if sys.argv[1:] == ['--list']:
    for name, (rule, test, path, _, _) in MUTANTS.items():
        print(f'{name}: rule {rule}, {path}, killed by {test}')
    sys.exit(0)
repo, name = sys.argv[1], sys.argv[2]
rule, test, path, old, new = MUTANTS[name]
text = open(f'{repo}/{path}').read()
if text.count(old) != 1:
    sys.exit(f'{name}: the site in {path} is not unique or is gone')
open(f'{repo}/{path}', 'w').write(text.replace(old, new))
print(f'{name}: rule {rule} broken in {path}; {test} must fail')
