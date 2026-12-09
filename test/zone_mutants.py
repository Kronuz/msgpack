#!/usr/bin/env python3
"""Makes one commit per mutant on top of REF, as branch mutant/msgpack-zone-decode/NAME, without a checkout.
usage: mutants.py REPO REF [NAME ...]  (default: every mutant)"""
import os, subprocess, sys, tempfile

REPO, REF = sys.argv[1], sys.argv[2]

def git(*args, input=None, env=None):
    return subprocess.run(['git', '-C', REPO, *args], input=input, capture_output=True, text=True, check=True, env=env).stdout.strip()

MUTANTS = {
    # O1: the value keeps a handle that does not own the zone.
    'o1-zone-not-held': ('msgpack_class.h', '\t\t  _zone(std::move(zone)),\n', '\t\t  _zone(std::shared_ptr<msgpack::zone>(), zone.get()),\n'),
    # O2: the body points at the caller's root instead of a header in the zone.
    'o2-root-is-callers': ('msgpack_class.h',
        '_obj(new (_zone->allocate_align(sizeof(msgpack::object), alignof(msgpack::object))) msgpack::object(root)),',
        '_obj(const_cast<msgpack::object*>(&root)),'),
    # O3: a copy takes the source's header, not a deep copy into its own zone.
    'o3-copy-shallow': ('msgpack_class.h', 'msgpack::object obj(*v._const_body->_obj, o.zone);', 'msgpack::object obj(*v._const_body->_obj);'),
    # O4: the default zone is one zone for every value.
    'o4-shared-default-zone': ('msgpack_class.h',
        'static MsgPack unserialize(std::string_view s, std::shared_ptr<msgpack::zone> zone = std::make_shared<msgpack::zone>());',
        'static MsgPack unserialize(std::string_view s, std::shared_ptr<msgpack::zone> zone = [] { static auto z = std::make_shared<msgpack::zone>(); return z; }());'),
    # O5: a stack of its own per document instead of the unpacker's.
    'o5-stack-per-document': ('xchange/rapidjson.hpp',
        '\t\t\t_stack.clear();\n\t\t\tzone_handler handler(zone, _stack, _max_depth);',
        '\t\t\tstd::vector<msgpack::object> _stack;\n\t\t\tzone_handler handler(zone, _stack, _max_depth);'),
    # Identity: a JSON 5 typed POSITIVE_INTEGER (the canonical type, not the DOM conversion's).
    'typing-canonical': ('xchange/rapidjson.hpp',
        '\t\t\tif (u <= static_cast<std::uint64_t>(std::numeric_limits<std::int32_t>::max())) {\n\t\t\t\treturn negative(',
        '\t\t\tif (u <= static_cast<std::uint64_t>(std::numeric_limits<std::int32_t>::max())) {\n\t\t\t\treturn positive(std::uint64_t(u)); (void)('),
    # Depth: the limit is not checked.
    'depth-unchecked': ('xchange/rapidjson.hpp', 'bool StartArray() { return ++_depth <= _max_depth; }', 'bool StartArray() { ++_depth; return true; }'),
    # Packing: pack<MsgPack> forwards to operator<< on the same type, which resolves back to itself (msg-2).
    'pack-recurses': ('msgpack_class.h', '\t\t\t\t\treturn o.pack(*v._const_body->_obj);\n', '\t\t\t\t\to << v;\n\t\t\t\t\treturn o;\n'),
}

base = git('rev-parse', REF)
for name in sys.argv[3:] or MUTANTS:
    path, old, new = MUTANTS[name]
    text = git('show', f'{base}:{path}') + '\n'
    assert text.count(old) == 1, (name, text.count(old))
    blob = git('hash-object', '-w', '--stdin', input=text.replace(old, new))
    with tempfile.NamedTemporaryFile(dir=os.path.dirname(os.path.abspath(__file__))) as idx:
        env = dict(os.environ, GIT_INDEX_FILE=idx.name)
        git('read-tree', base, env=env)
        mode = git('ls-tree', base, path).split()[0]
        git('update-index', '--cacheinfo', f'{mode},{blob},{path}', env=env)
        tree = git('write-tree', env=env)
    commit = git('commit-tree', tree, '-p', base, '-m', f'mutant {name}: {path}\n\nReverts one rule of docs/mechanisms/zone-decode.md or one fix; a test must fail.')
    git('update-ref', f'refs/heads/mutant/msgpack-zone-decode/{name}', commit)
    print(name, commit[:12])
