#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Slidal contributors
# SPDX-License-Identifier: GPL-3.0-or-later
"""Discover Slint components/bindings, then join them to local theme declarations."""
import argparse
import bisect
import json
import posixpath
import re
from collections import Counter
from dataclasses import dataclass, field
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
LEXICAL = re.compile(r'//[^\n]*|/\*[\s\S]*?\*/|"(?:\\.|[^"\\])*"')
COMPONENT = re.compile(r'\b(export\s+)?component\s+([\w-]+)(?:\s+inherits\s+[\w-]+)?\s*$')
ELEMENT = re.compile(r'(?:(\b[\w-]+)\s*:=\s*)?\b([A-Z][\w-]*)\s*$')
NAME = r'[a-z][\w-]*'
BINDING = re.compile(
    rf'(?m)(?:^[ \t]*|(?<=[{{;}}])[ \t]*)(?:(?:(?:in-out|in|out|private)\s+)?'
    rf'property\s*<([^>\n]+)>\s*)?({NAME}(?:\.{NAME})*)\s*(?::(?!=)|<=>)')
PUBLIC = re.compile(r'^\.[a-z][a-z0-9-]*(?: > \.[a-z][a-z0-9-]*)*$')
MARK = re.compile(r'(?m)^[ \t]*// @(theme-group|theme|css) (.+)$')
PROPERTY_DEFINITION = re.compile(r'THEME_PROPERTY\((\w+), "([^"]+)", "([^"]+)", "([^"]+)"\)')
VALUE_TYPES = {name: (kind, syntax, output) for kind, name, syntax, output in
               PROPERTY_DEFINITION.findall((ROOT / 'src/core/theme/properties.def').read_text(encoding='utf-8'))}
ACCESSORS = {name: (kind, syntax) for name, kind, syntax in re.findall(
    r'THEME_VALUE\("([\w-]+)", (\w+), "([^"]+)"\)',
    (ROOT / 'src/core/theme/value-types.def').read_text(encoding='utf-8'))}
CALL = re.compile(r'\bStyle\.([\w-]+)\(\s*(root\.theme-target|"[^"]+")\s*,\s*"([\w-]+)"\s*,\s*([^,]+),')


def slug(name):
    return re.sub(r'([a-z0-9])([A-Z])', r'\1-\2', name).lower()


def component_selector(file, name, exported):
    part = '.' + slug(name)
    if not exported and slug(name) != Path(file).stem:
        return '.' + Path(file).stem + ' > ' + part
    return part


@dataclass
class Site:
    file: str
    line: int
    element: str
    name: str
    value: str
    css: str = ''


@dataclass
class Entry:
    selector: str
    file: str
    line: int
    owner: str
    states: str = ''
    preview: str = ''
    pick: str = ''
    properties: dict = field(default_factory=dict)
    sites: list = field(default_factory=list)
    base: str = ''
    contextual: set = field(default_factory=set)
    static: set = field(default_factory=set)
    channels: dict = field(default_factory=dict)

    @property
    def status(self):
        if self.properties:
            return 'Styleable'
        return 'Inspectable only' if self.pick else 'Needs wiring'

    def pending(self):
        return sorted({s.name for s in self.sites if s.name and not s.css})

    def pending_locations(self):
        lines = {}
        for site in self.sites:
            if site.name and not site.css:
                lines.setdefault(site.name, set()).add(site.line)
        return '\n'.join(f'{name} · ' + ', '.join(f'L{i}' for i in sorted(lines[name]))
                         for name in sorted(lines))


@dataclass
class Scope:
    component: str = ''
    owner: str = ''
    element: str = ''
    ui: bool = False
    inspect_children_only: bool = False
    own_bindings: set = field(default_factory=set)
    definition: bool = False


class Inventory:
    def __init__(self):
        self.entries = {}
        self.hooks = {}
        self.sources = set()
        self.exempt = {}
        self.sites = []
        self.components = {}
        self.component_names = Counter()
        self.classes = {}
        self.parents = {}
        self.bindings = []
        self.pointer_roles = set()
        self.imports = {}
        self.root_targets = set()
        self.carriers = {}
        self.readers = []

    def add(self, selector, file, line, owner, options):
        if selector in self.entries:
            raise ValueError(f'{file}:{line} duplicate target {selector}; give this part a stable @theme name')
        entry = Entry(selector, file, line, owner, **options)
        self.entries[selector] = entry
        return entry

    def hook(self, literal, mode, file, line):
        match = re.fullmatch(r'"([^"]+)"', literal.strip())
        if not match or not PUBLIC.fullmatch(match[1]):
            raise ValueError(f'{file}:{line} expected a literal public selector in {mode}')
        modes, _, _ = self.hooks.setdefault(match[1], (set(), file, line))
        modes.add(mode)

    def scan(self, ui):
        source = 'src/core/theme/registry.h'
        language = (ROOT / source).read_text(encoding='utf-8')
        definition = re.search(r'\broot_selector\s*=\s*"([^"]+)"', language)
        line = language.count('\n', 0, definition.start()) + 1
        root = self.add(definition[1], source, line, 'Stylesheet', {})
        root.properties['--*'] = ('custom property value', 'Stylesheet::expand (root variable resolution)', 'Variable')
        files = sorted(ui.rglob('*.slint'))
        contents = {p.relative_to(ui.parent).as_posix(): p.read_text(encoding='utf-8-sig') for p in files}
        exempt_types = set()
        for file, text in contents.items():
            reason = re.search(r'(?m)^// @theme-exempt-file (.+)$', text)
            if reason:
                self.exempt[file] = reason[1]
                exempt_types.update(re.findall(r'\bcomponent\s+([\w-]+)', text))
            else:
                declarations = re.finditer(r'\b(export\s+)?component\s+([\w-]+)', LEXICAL.sub(' ', text))
                self.component_names.update(component_selector(file, d[2], d[1]) for d in declarations)
        for file, text in contents.items():
            self.sources.add(file)
            if file not in self.exempt:
                for imported in re.finditer(r'\b(?:import|export)\s*\{([^}]+)}\s*from\s*"([^"]+)"', text):
                    source = posixpath.normpath(posixpath.join(posixpath.dirname(file), imported[2]))
                    for item in imported[1].split(','):
                        names = item.strip().split(' as ')
                        if names[0]:
                            self.imports[file, names[-1]] = source, names[0]
                self.scan_file(file, text, exempt_types)
        collected = {id(site) for site in self.sites}
        for owner, name, site, method, contextual, static, channel in self.bindings:
            if owner not in self.entries:
                raise ValueError(f'{site.file}:{site.line} style binding refers to unknown target {owner}')
            entry = self.entries[owner]
            if id(site) not in collected:
                self.sites.append(site)
                entry.sites.append(site)
                collected.add(id(site))
            kind, syntax = ACCESSORS[method]
            evidence = f'{site.file}:{site.line} {site.name} = {site.value}'
            if contextual:
                if owner not in self.root_targets:
                    raise ValueError(f'{site.file}:{site.line} {owner} must initialize its theme-target')
                entry.contextual.add(name)
                entry.channels.setdefault(name, {}).setdefault(channel, []).append(evidence)
            if name in entry.properties:
                old_syntax, previous, old_kind = entry.properties[name]
                if old_kind != kind:
                    raise ValueError(f'{evidence}: incompatible types for {owner} {name}')
                evidence = previous + '\n' + evidence
            entry.properties[name] = syntax, evidence, kind
            if static:
                entry.static.add(name)
            site.css = name
        # A component exports only properties whose live binding consumes its instance selector.
        def inherit(entry, seen):
            if entry.selector not in self.parents:
                return
            file, parent, overrides = self.parents.pop(entry.selector)
            symbol = file, parent
            visited = set()
            while symbol not in self.classes and symbol in self.imports and symbol not in visited:
                visited.add(symbol)
                symbol = self.imports[symbol]
            if symbol not in self.classes:
                raise ValueError(f'{file}: unknown style base {parent}')
            base = self.classes[symbol]
            if base in seen:
                raise ValueError(f'cyclic style base {base}')
            source = self.entries[base]
            inherit(source, seen | {base})
            entry.base = base
            for name in sorted(source.contextual):
                if name not in entry.properties:
                    channels = {key: sites for key, sites in source.channels[name].items() if key not in overrides}
                    if not channels:
                        continue
                    syntax, _, kind = source.properties[name]
                    entry.properties[name] = syntax, '\n'.join(s for sites in channels.values() for s in sites), kind
                    entry.contextual.add(name)
                    entry.channels[name] = channels
                    if name in source.static:
                        entry.static.add(name)
            entry.states = ','.join(sorted(set(filter(None, (entry.states + ',' + source.states).split(',')))))
        for entry in self.entries.values():
            inherit(entry, {entry.selector})
        for site, component, qualifier, name in self.readers:
            scope = (site.file, component) if qualifier == 'root' else self.imports.get(
                (site.file, qualifier), (site.file, qualifier))
            if source := self.carriers.get((*scope, name)):
                site.css = 'via ' + source
        for selector, (access, file, line) in self.hooks.items():
            if selector not in self.entries:
                raise ValueError(f'{file}:{line} inspector advertises an unregistered part {selector}')
            self.entries[selector].pick = ', '.join(sorted(access))
        for entry in self.entries.values():
            role = entry
            while role:
                if role.selector in self.pointer_roles:
                    entry.pick = ', '.join(sorted(set(filter(None, entry.pick.split(', '))) | {'pointer'}))
                    break
                role = self.entries.get(role.base)

    def scan_file(self, file, text, exempt_types):
        # Mask strings and comments without shifting source locations. Discover elements
        # and bindings independently of annotations so unannotated additions appear too.
        masked = LEXICAL.sub(lambda m: re.sub(r'[^\n]', ' ', m[0]), text)
        starts = [0] + [m.end() for m in re.finditer('\n', text)]
        marks = {bisect.bisect_right(starts, m.start()) + 1: (m[1], m[2].strip())
                 for m in MARK.finditer(text)}
        events = [(m.start(), m[0], m) for m in re.finditer(r'[{};]', masked)]
        events.extend((m.start(2), 'binding', m) for m in BINDING.finditer(masked))
        stack = [Scope()]
        lookups = {}
        consumers = []
        boundary = 0
        for offset, event, match in sorted(events, key=lambda e: e[0]):
            parent = stack[-1]
            line = bisect.bisect_right(starts, offset)
            mark, arg = marks.get(line, ('', ''))
            if event == 'binding':
                parent.own_bindings.add(match[2])
                if match[2] == 'theme-target':
                    literal = re.match(r'\s*"([^"]+)"', text[match.end():])
                    if literal:
                        if literal[1] != parent.owner:
                            raise ValueError(f'{file}:{line} theme-target must match its public selector {parent.owner}')
                        if parent.definition:
                            self.root_targets.add(parent.owner)
                        if not match[1]:
                            cls = supertype if parent.definition else parent.element
                            self.parents[parent.owner] = (file, cls, parent.own_bindings)
                end = expression_end(masked, match.end())
                expression = text[match.end():end].strip()
                call = CALL.match(expression)
                accessor = re.match(r'Style\.([\w-]+)\(', expression)
                if accessor and accessor[1] in ACCESSORS and not call:
                    raise ValueError(f'{file}:{line} expected a public selector or root.theme-target and a literal CSS property')
                if call:
                    kind, target, key, state = call.groups()
                    if kind not in ACCESSORS:
                        raise ValueError(f'{file}:{line} unknown Style accessor {kind}')
                    dynamic = target == 'root.theme-target'
                    owner = self.classes[file, parent.component] if dynamic else target[1:-1]
                    binding = Site(file, line, parent.element, match[2], ' '.join(expression.split()))
                    self.bindings.append((owner, key, binding, kind, dynamic, state.strip() == '0',
                                          match[2] if parent.definition else None))
                    if parent.definition and match[1]:
                        self.carriers[file, parent.component, match[2]] = f'{owner} {key}'
                if parent.element == 'InspectPart' and match[2] == 'selector':
                    selector = text[match.end():expression_end(masked, match.end())].strip()
                    if selector == 'root.theme-target':
                        self.pointer_roles.add(self.classes[file, parent.component])
                    else:
                        self.hook(selector, 'pointer', file, line)
                if match[1] == '[InspectorPart]':
                    stop = expression_end(masked, match.end())
                    for hook in re.finditer(r'\bselector\s*:', masked[match.end():stop]):
                        start = match.end() + hook.end()
                        literal = re.match(r'\s*"[^"]+"', text[start:stop])
                        self.hook(literal[0] if literal else '', 'hidden part', file, bisect.bisect_right(starts, start))
                if not parent.ui or parent.inspect_children_only:
                    continue
                name = match[2]
                if match[1] == 'ResolvedAppearance':
                    lookup = re.match(r'\s*Appearance\.resolve\(\s*"([^"]+)"', text[match.end():])
                    if lookup:
                        lookups[parent.component, parent.owner, name] = lookup[1]
                if name.startswith('accessible-') or name in ('theme-target', 'theme-state'):
                    continue
                if match[1] and match[1] not in ('length', 'physical-length', 'color', 'brush', 'duration', 'image', 'angle', 'easing') and mark != 'theme-group':
                    continue
                stop = expression_end(masked, match.end())
                value = ' '.join(text[match.end():stop].split())
                site = Site(file, line, parent.element, name, value)
                if call:
                    site = binding
                elif ref := re.fullmatch(r'(root|[A-Z][\w-]*)\.([\w-]+)', value):
                    self.readers.append((site, parent.component, ref[1], ref[2]))
                entry = self.entries[parent.owner]
                if mark == 'theme-group':
                    entry = self.add(arg, file, line, parent.component, {})
                    del marks[line]
                if mark == 'css':
                    prop = arg
                    if prop not in VALUE_TYPES:
                        raise ValueError(f'{file}:{line} unknown @css property {prop}')
                    kind, syntax, output = VALUE_TYPES[prop]
                    if prop in entry.properties:
                        raise ValueError(f'{file}:{line} duplicate @css {prop}')
                    reference = re.search(r'\b(root|self)\.([\w-]+)\.' + re.escape(output) + r'\b', value)
                    if not reference:
                        raise ValueError(f'{file}:{line} @css {prop} must consume the resolved {output} field')
                    bridge_owner = next(s.owner for s in stack if s.component == parent.component) if reference[1] == 'root' else parent.owner
                    consumers.append(((parent.component, bridge_owner, reference[2]), entry.selector, line))
                    entry.properties[prop] = syntax, f'{file}:{line} {name} = {value}', kind
                    site.css = prop
                    del marks[line]
                self.sites.append(site)
                entry.sites.append(site)
                continue
            if event == '{':
                head = masked[boundary:offset]
                definition = COMPONENT.search(head)
                element = ELEMENT.search(head) if parent.ui else None
                scope = Scope()
                if glob := re.search(r'\bglobal\s+([\w-]+)\s*$', head):
                    scope = Scope(component=glob[1], definition=True)
                if definition or element:
                    component = definition[2] if definition else parent.component
                    kind = component if definition else element[2]
                    if kind in exempt_types:
                        # The wrapper is inspector infrastructure. Children supplied by
                        # an application component still belong to that component.
                        scope = Scope(component, parent.owner, kind, True, True)
                    else:
                        if definition:
                            selector = component_selector(file, component, definition[1])
                            if self.component_names[selector] > 1:
                                module = Path(file).with_suffix('').parts[1:]
                                if selector.split(' > ', 1)[0] == '.' + module[-1]:
                                    module = module[:-1]
                                selector = ''.join('.' + part + ' > ' for part in module) + selector
                        else:
                            selector = parent.owner
                            if element[1] and kind not in ('Timer', 'TouchArea', 'FocusScope'):
                                selector = parent.owner + ' > .' + element[1]
                        options = {}
                        if mark == 'theme':
                            selector, _, flags = arg.partition('|')
                            selector = selector.strip()
                            options = dict(field.split('=', 1) for field in flags.split())
                            if not PUBLIC.fullmatch(selector):
                                raise ValueError(f'{file}:{line} invalid public selector {selector}')
                            for option, states in options.items():
                                if option not in ('states', 'preview') or set(states.split(',')) - {'hover', 'selected'}:
                                    raise ValueError(f'{file}:{line} invalid theme option {option}={states}')
                            del marks[line]
                        if definition or selector != parent.owner:
                            self.add(selector, file, line, component, options)
                        if definition:
                            self.components.setdefault(file, []).append(component)
                            self.classes[file, component] = selector
                            inherited = re.search(r'\binherits\s+([\w-]+)', definition[0])
                            supertype = inherited[1] if inherited else ''
                        scope = Scope(component, selector, kind, True, definition=bool(definition))
                        site = Site(file, line, kind, '', '')
                        self.sites.append(site)
                        self.entries[selector].sites.append(site)
                elif parent.ui and (re.search(r'\banimate\s+[\w.*-]+\s*$', head)
                                    or re.search(r'\b(?:in|out|in-out)\s*$', head)
                                    or head.rstrip().endswith(':')):
                    scope = parent
                stack.append(scope)
            elif event == '}':
                if len(stack) == 1:
                    raise ValueError(f'{file}:{line} unmatched closing brace')
                stack.pop()
            boundary = offset + 1
        if marks:
            raise ValueError(f'{file}:{min(marks)} theme annotation did not match a declaration')
        if len(stack) != 1:
            raise ValueError(f'{file}: unbalanced Slint source')
        for bridge, selector, line in consumers:
            if lookups.get(bridge) != selector:
                raise ValueError(f'{file}:{line} @css for {selector} must read a style resolved for that selector')

    def ordered(self):
        return sorted(self.entries.values(), key=lambda e: e.selector)


def expression_end(masked, start):
    depth = 0
    for token in re.finditer(r'[;{}\[\]()]', masked[start:]):
        mark = token[0]
        if mark in '{[(':
            depth += 1
        elif mark in ')]}':
            if not depth:
                return start + token.start()
            depth -= 1
            if not depth and mark == '}':
                return start + token.end()
        elif not depth:
            return start + token.start()
    return len(masked)


def mask(states):
    flags = {'hover': 'hovered', 'selected': 'selected'}
    return ' | '.join(flags[s] for s in sorted(set(states.split(','))) if s) or '0'


def header(inventory):
    q = lambda value: json.dumps(value, ensure_ascii=False)
    out = ['// Generated from Slint source by cmake/generate_theme_registry.py.', '#pragma once',
           '#include "core/theme/registry.h"', 'namespace slidal::theme::generated {']
    entries = []
    for i, e in enumerate(inventory.ordered()):
        props = '{}'
        if e.properties:
            props = f'props_{i}'
            out.append(f'inline constexpr PropertySpec {props}[] = {{')
            for name, (syntax, source, kind) in e.properties.items():
                out.append('    {' + ', '.join(map(q, (name, syntax, source))) + ', Property::' + kind +
                           ', ' + ('true' if name in e.contextual else 'false') +
                           ', ' + ('0' if name in e.static else mask(e.states)) + '},')
            out.append('};')
        strings = [e.selector, e.status, f'{e.file}:{e.line}', e.pick, e.pending_locations(), e.base]
        entries.append('    {' + ', '.join(map(q, strings)) +
                       f', {mask(e.states)}, {mask(e.preview)}, {props}' + '},')
    return '\n'.join(out + ['inline constexpr TargetSpec entries[] = {'] + entries + ['};', '}', ''])


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--header', type=Path, required=True)
    args = parser.parse_args()
    inventory = Inventory()
    inventory.scan(ROOT / 'ui')
    args.header.write_text(header(inventory), encoding='utf-8')


if __name__ == '__main__':
    main()
