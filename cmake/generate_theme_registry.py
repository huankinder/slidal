#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Slidal contributors
# SPDX-License-Identifier: GPL-3.0-or-later
"""Expand local @style declarations and inventory the bindings used by the Slint compiler."""
import argparse
import bisect
import json
import posixpath
import re
import shlex
from collections import Counter
from dataclasses import dataclass, field
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
LEXICAL = re.compile(r'//[^\n]*|/\*[\s\S]*?\*/|"(?:\\.|[^"\\])*"')
COMPONENT = re.compile(r'\b(export\s+)?component\s+([\w-]+)(?:\s+inherits\s+[\w-]+)?\s*$')
ELEMENT = re.compile(r'(?:(\b[\w-]+)\s*:=\s*)?\b([A-Z][\w-]*)\s*$')
NAME = r'[a-z][\w-]*'
ANIMATION = re.compile(r'\banimate\s+[\w.*-]+(?:\s*,\s*[\w.*-]+)*\s*$')
BINDING = re.compile(
    rf'(?m)(?:^[ \t]*|(?<=[{{;}}])[ \t]*)(?:(?:(?:in-out|in|out|private)\s+)?'
    rf'property\s*<([^>\n]+)>\s*)?({NAME}(?:\.{NAME})*)\s*(?::(?!=)|<=>)')
SCOPE_BINDINGS = {'theme-target', 'theme-state', 'theme-parent', 'theme-context', 'active-state'}
VISUAL_TYPES = {'length', 'physical-length', 'color', 'brush', 'duration', 'image', 'angle', 'easing'}
PUBLIC = re.compile(r'^\.[a-z][a-z0-9-]*(?: > \.[a-z][a-z0-9-]*)*$')
MARK = re.compile(r'(?m)^[ \t]*// @(theme-group|theme|css) (.+)$')
PROPERTY_DEFINITION = re.compile(r'THEME_PROPERTY\((\w+), "([^"]+)", "([^"]+)", "([^"]+)"\)')
VALUE_TYPES = {name: (kind, syntax, output) for kind, name, syntax, output in
               PROPERTY_DEFINITION.findall((ROOT / 'src/core/theme/properties.def').read_text(encoding='utf-8'))}
ACCESSORS = {name: (kind, syntax) for name, kind, syntax in re.findall(
    r'THEME_VALUE\("([\w-]+)", (\w+), "([^"]+)"\)',
    (ROOT / 'src/core/theme/value-types.def').read_text(encoding='utf-8'))}
CALL = re.compile(r'\bStyle\.([\w-]+)\(\s*(root\.theme-target|"[^"]+")\s*,\s*"([\w-]+)"\s*,\s*([^,]+),')

# Slint names on the left, public stylesheet names on the right.
CSS_NAMES = {
    'spacing': 'gap', 'alignment': 'justify-content', 'cross-axis-alignment': 'align-items',
    'horizontal-alignment': 'text-align', 'image-fit': 'object-fit', 'fill': 'icon-fill',
    'duration': 'transition-duration', 'easing': 'transition-timing-function', 'visible': 'visibility',
}
FIELD_ACCESSORS = {
    'background': 'paint', 'fill': 'paint', 'stroke': 'paint', 'color': 'ink',
    'spacing': 'metric', 'alignment': 'justify', 'cross-axis-alignment': 'align',
    'horizontal-alignment': 'text-align', 'vertical-alignment': 'vertical-align',
    'font-size': 'size', 'font-weight': 'weight', 'font-family': 'family', 'default-font-size': 'size',
    'image-fit': 'fit', 'opacity': 'opacity', 'visible': 'shown',
    'interval': 'time', 'duration': 'time', 'easing': 'curve', 'transition-duration': 'time',
    'icon-size': 'metric', 'cover-size': 'metric', 'avatar-size': 'metric', 'radius': 'metric',
    'icon-lift': 'metric', 'heading-size': 'size', 'details-size': 'size', 'heading-weight': 'weight',
    'subtitle-size': 'size', 'title-size': 'size', 'compact-title-size': 'size',
    'show-knob': 'shown', 'visibility': 'shown', 'order': 'order', 'column-stretch': 'stretch',
    'max-columns': 'stretch', 'row-count': 'stretch', 'description-lines': 'stretch',
    'artwork-plays': 'stretch', 'tilt-degrees': 'stretch',
    'justify-self': 'anchor', 'align-self': 'anchor', 'navigation-alignment': 'anchor',
    'default-view': 'collection-view', 'owned-playlist-subtitle': 'playlist-subtitle',
    'active-position': 'opacity', 'shimmer-strength': 'opacity', 'enter-scale': 'opacity',
    'artwork-area-weight': 'opacity',
}
for field_name in (
    'x', 'y', 'width', 'height', 'min-width', 'min-height', 'max-width', 'max-height',
    'padding', 'padding-top', 'padding-right', 'padding-bottom', 'padding-left',
    'border-width', 'border-radius', 'border-top-left-radius', 'border-top-right-radius',
    'border-bottom-left-radius', 'border-bottom-right-radius', 'drop-shadow-blur',
    'drop-shadow-offset-x', 'drop-shadow-offset-y', 'stroke-width',
):
    FIELD_ACCESSORS[field_name] = 'metric'
TYPE_ACCESSORS = {
    'length': 'metric', 'color': 'ink', 'brush': 'paint', 'duration': 'time', 'easing': 'curve',
    'image': 'bitmap', 'bool': 'shown', 'LayoutAlignment': 'justify', 'ImageFit': 'fit',
    'TextHorizontalAlignment': 'text-align', 'TextVerticalAlignment': 'vertical-align',
}


@dataclass(frozen=True)
class StyleField:
    location: str
    target: str
    keys: tuple
    state: str
    parent: str

    def expand(self, name, declared_type, fallback):
        key = self.keys[0]
        method = FIELD_ACCESSORS.get(name) or FIELD_ACCESSORS.get(key) or TYPE_ACCESSORS.get(declared_type)
        if not method and key.endswith('-visibility'):
            method = 'shown'
        if not method and key.endswith('-opacity'):
            method = 'opacity'
        if not method and key.endswith('-font-family'):
            method = 'family'
        if not method and key in ('library-layout', 'playlist-subtitle', 'playlist-tooltip',
                                  'sidebar-toggle-icon', 'view-all-layout', 'base-palette'):
            method = key
        if not method and name.endswith(('-color', '-ink')):
            method = 'ink'
        if not method and name.endswith(('-width', '-height')):
            method = 'metric'
        if not method and name.endswith(('-background', '-fill')):
            method = 'paint'
        # Reduced motion must still suppress a duration supplied by a stylesheet.
        motion = method == 'time' and fallback.startswith('Theme.motion(')
        if motion:
            inner = fallback[len('Theme.motion('):-1]
            if not fallback.endswith(')') or expression_end(LEXICAL.sub(' ', inner), 0) != len(inner):
                raise ValueError(f'{self.location} expected a single Theme.motion call for {name}')
            fallback = inner.strip()
        if not method or not fallback or fallback.startswith('Style.'):
            raise ValueError(f'{self.location} cannot expand @style {name}; use an explicit Style accessor')
        for key in reversed(self.keys):
            fallback = f'Style.{method}({self.target}, "{key}", {self.state}, {self.parent}, {fallback})'
        return f'Theme.motion({fallback})' if motion else fallback


def style_fields(declaration, location, owner, component):
    """Resolve a local @style list once, without affecting nested elements."""
    fields, _, options = declaration.partition('|')
    args = {}
    try:
        words = shlex.split(options)
    except ValueError as error:
        raise ValueError(f'{location} invalid @style options: {error}') from error
    for option in words:
        key, _, value = option.partition('=')
        if key == 'target':
            valid = value == 'root' or PUBLIC.fullmatch(value)
        else:
            valid = key in ('state', 'parent') and re.fullmatch(rf'{NAME}(?:\.{NAME})*|0', value)
        if key in args or not valid:
            raise ValueError(f'{location} invalid @style option {option}')
        args[key] = value
    selector = args.get('target', 'root' if owner == component else owner)
    if not fields.strip() or not selector or (not owner and selector == 'root'):
        raise ValueError(f'{location} expected @style fields and a target')
    target = 'root.theme-target' if selector == 'root' else f'"{selector}"'
    default_parent = 'root.theme-parent' if selector == 'root' else 'root.theme-context'
    parent = args.get('parent', default_parent if owner else '0')
    state = args.get('state', '0')
    for item in fields.split():
        match = re.fullmatch(rf'({NAME})(?:=({NAME}(?:/{NAME})*))?', item)
        if not match:
            raise ValueError(f'{location} invalid @style field {item}')
        name, alias = match.groups()
        keys = tuple(alias.split('/')) if alias else (CSS_NAMES.get(name, name),)
        if len(set(keys)) != len(keys):
            raise ValueError(f'{location} repeated @style fallback in {item}')
        yield name, StyleField(location, target, keys, state, parent)


STYLE_SOURCE = (ROOT / 'ui/style.slint').read_text(encoding='utf-8')
STATE_SOURCE = STYLE_SOURCE.split('export global ThemeStates {', 1)[1].split('}', 1)[0]
STATES = dict((name, int(bit)) for name, bit in re.findall(r'out property <int> ([a-z-]+): (\d+);', STATE_SOURCE))
if len(set(STATES.values())) != len(STATES) or any(b <= 0 or b & (b - 1) for b in STATES.values()):
    raise ValueError('ThemeStates must define distinct positive state bits')


def style_calls(expression):
    if 'Style.' not in expression:
        return
    # Each branch of a conditional may read a different theme property.
    # Mask literals without shifting the original selector and key offsets.
    masked = LEXICAL.sub(lambda token: ' ' * len(token[0]), expression)
    for accessor in re.finditer(r'\bStyle\.([\w-]+)\(', masked):
        call = CALL.match(expression, accessor.start())
        if accessor[1] in ACCESSORS or (accessor.start() == 0 and call):
            yield call


def style_operands(expression, declared_type):
    """Track named results and bounds, never incidental reads in arithmetic or conditions."""
    masked = LEXICAL.sub(' ', expression)
    if bounds := re.fullmatch(r'(?:min|max|clamp)\(([^()]*)\)', masked, re.DOTALL):
        operands = bounds[1].split(',')
    elif any(c in masked for c in '()[]{}'):
        return []
    elif '?' in masked:
        operands = re.split(r'[?:]', masked)[1:]
    elif declared_type == 'bool' and (limit := re.search(r'[<>]=?\s*root\.([\w-]+)$', masked)):
        return [limit[1]]
    else:
        return []
    return [ref[1] for operand in operands if (ref := re.fullmatch(r'\s*root\.([\w-]+)\s*', operand))]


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
    children: set = field(default_factory=set)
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
    offset: int = 0
    styles: dict = field(default_factory=dict)


class Inventory:
    def __init__(self):
        self.entries = {}
        self.hooks = {}
        self.sources = set()
        self.expanded = {}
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
        self.operand_sites = []
        self.readers = []
        self.mounts = []
        self.uses = []
        self.instance_targets = {}
        self.scoped_classes = set()
        self.passed_scopes = {}
        self.shared_states = set()
        self.state_sources = []
        self.scope_roles = {}
        self.scope_reads = []
        self.forwarded_scopes = []

    def component_symbol(self, file, name):
        symbol = file, name
        visited = set()
        while symbol not in self.classes and symbol in self.imports and symbol not in visited:
            visited.add(symbol)
            symbol = self.imports[symbol]
        return symbol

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
            self.expanded[file] = text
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
            symbol = self.component_symbol(file, parent)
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
        # A local size or threshold can be read by a later binding or a child component.
        derived = {}
        for site, scope, operands, is_property in self.operand_sites:
            sources = [self.carriers[(*scope, name)] for name in operands if (*scope, name) in self.carriers]
            if sources:
                origin = ', '.join(dict.fromkeys(sources))
                site.css = 'via ' + origin
                if is_property:
                    derived[(*scope, site.name)] = origin
        self.carriers.update(derived)
        for site, component, qualifier, name in self.readers:
            scope = (site.file, component) if qualifier == 'root' else self.imports.get(
                (site.file, qualifier), (site.file, qualifier))
            if source := self.carriers.get((*scope, name)):
                site.css = 'via ' + source
        for selector, (access, file, line) in self.hooks.items():
            if selector not in self.entries:
                raise ValueError(f'{file}:{line} inspector advertises an unregistered part {selector}')
            self.entries[selector].pick = ', '.join(sorted(access))
        for file, component, parent, selector, kind, offset, line in self.mounts:
            symbol = self.component_symbol(file, kind)
            cls = self.classes.get(symbol)
            mount = file, offset
            base = cls
            while base:
                if base in self.scoped_classes and mount not in self.passed_scopes:
                    raise ValueError(f'{file}:{line} {kind} must pass its enclosing theme-parent')
                base = self.entries[base].base
            mode = 'Owner' if not cls or mount in self.shared_states else 'Independent'
            target = self.instance_targets.get(mount, cls)
            child = selector if selector != parent else target
            if child and child != parent:
                self.entries[parent].children.add((child, mode))
            # A local ID groups nested elements but doesn't change the mounted
            # component's theme-target. Also follow the scope it actually reads.
            if target and mount in self.passed_scopes:
                self.scope_reads.append((file, component, self.passed_scopes[mount], target, mode))
        for source, target in self.state_sources:
            states = set((self.entries[target].states + ',' + self.entries[source].states).split(','))
            self.entries[target].states = ','.join(sorted(filter(None, states)))
        # A shared component can receive a different named parent scope at each
        # mount or inheritance site. Compile its children in every supplied scope.
        inputs = {}
        for file, component, kind, prop, source in self.forwarded_scopes:
            if source == 'theme-context':
                parent = self.classes[file, component]
            else:
                parent = self.scope_roles.get((file, component, source))
            if parent:
                symbol = self.component_symbol(file, kind)
                inputs.setdefault((*symbol, prop), set()).add(parent)
        for file, component, scope, child, mode in self.scope_reads:
            if scope == 'root.theme-context':
                self.uses.append((self.classes[file, component], child, mode))
            elif scope.startswith('root.'):
                key = file, component, scope[5:]
                self.uses.append((self.scope_roles.get(key), child, mode))
                for parent in inputs.get(key, ()):
                    self.uses.append((parent, child, mode))
        for parent, child, mode in self.uses:
            if parent and parent != child and child in self.entries:
                self.entries[parent].children.add((child, mode))
        for entry in self.entries.values():
            role = entry
            if entry.properties and entry.selector != ':root':
                entry.properties['--*'] = ('custom property value', 'Inherited by logical children', 'Variable')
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
        events.extend((m.start(), 'style', m) for m in LEXICAL.finditer(text)
                      if re.match(r'//\s*@style\b', m[0]))
        events.extend((m.start(2), 'binding', m) for m in BINDING.finditer(masked))
        events.extend((m.start(), 'scope-contract', m) for m in
                      re.finditer(r'\bin\s+property\s*<int>\s+theme-parent\s*;', masked))
        stack = [Scope()]
        lookups = {}
        consumers = []
        replacements = []
        boundary = 0
        for offset, event, match in sorted(events, key=lambda e: e[0]):
            parent = stack[-1]
            line = bisect.bisect_right(starts, offset)
            mark, arg = marks.get(line, ('', ''))
            if event == 'style':
                component = self.classes.get((file, parent.component))
                declaration = match[0].partition('@style')[2]
                for name, rule in style_fields(declaration, f'{file}:{line}', parent.owner, component):
                    if name in parent.styles or name in parent.own_bindings:
                        raise ValueError(f'{file}:{line} duplicate or late @style field {name}')
                    parent.styles[name] = rule
                replacements.append((offset, match.end(), ''))
                continue
            if event == 'scope-contract':
                if parent.definition:
                    self.scoped_classes.add(parent.owner)
                continue
            if event == 'binding':
                # Struct members in a model literal were scanned with the enclosing property.
                if not parent.component:
                    continue
                parent.own_bindings.add(match[2])
                end = expression_end(masked, match.end())
                expression = text[match.end():end].strip()
                if rule := parent.styles.pop(match[2], None):
                    if match[0].endswith('<=>'):
                        raise ValueError(f'{rule.location} @style requires a one-way binding for {match[2]}')
                    start = text.index(expression, match.end(), end)
                    stop = start + len(expression)
                    expression = rule.expand(match[2], match[1], expression)
                    replacements.append((start, stop, expression))
                if match[2] == 'theme-parent':
                    if match[1] and parent.definition:
                        self.scoped_classes.add(parent.owner)
                    else:
                        self.passed_scopes[file, parent.offset] = expression
                if match[2] == 'theme-target':
                    literal = re.match(r'\s*"([^"]+)"', text[match.end():])
                    if literal:
                        if literal[1] != parent.owner:
                            raise ValueError(f'{file}:{line} theme-target must match its public selector {parent.owner}')
                        self.instance_targets[file, parent.offset] = literal[1]
                        if parent.definition:
                            self.root_targets.add(parent.owner)
                        if not match[1]:
                            cls = supertype if parent.definition else parent.element
                            self.parents[parent.owner] = (file, cls, parent.own_bindings)
                if (parent.ui and match[2].endswith('-parent') and match[2] != 'theme-parent'
                        and re.fullmatch(r'root\.[\w-]+', expression)):
                    kind = supertype if parent.definition else parent.element
                    self.forwarded_scopes.append((file, parent.component, kind, match[2], expression[5:]))
                if match[2] == 'theme-state' and expression == 'root.theme-state':
                    self.shared_states.add((file, parent.offset))
                branch = re.match(r'Style\.scope\((root\.[\w-]+),\s*"([^"]+)",\s*([^)]*)\)', expression)
                if branch:
                    self.scope_roles[file, parent.component, match[2]] = branch[2]
                    state_mode = 'Base' if branch[3] == '0' else 'Owner'
                    self.scope_reads.append((file, parent.component, branch[1], branch[2], state_mode))
                binding = None
                for call in style_calls(expression):
                    if not call:
                        raise ValueError(f'{file}:{line} expected a public selector or root.theme-target and a literal CSS property')
                    kind, target, key, state = call.groups()
                    if kind not in ACCESSORS:
                        raise ValueError(f'{file}:{line} unknown Style accessor {kind}')
                    scope = re.match(r'\s*(root\.[\w-]+)\s*,', expression[call.end():])
                    if state.strip() == 'root.theme-state' and target.startswith('"'):
                        self.state_sources.append((self.classes[file, parent.component], target[1:-1]))
                    if scope and target.startswith('"'):
                        state_mode = 'Base' if state.strip() == '0' else 'Owner'
                        self.scope_reads.append((file, parent.component, scope[1], target[1:-1], state_mode))
                    dynamic = target == 'root.theme-target'
                    owner = self.classes[file, parent.component] if dynamic else target[1:-1]
                    binding = Site(file, line, parent.element, match[2], ' '.join(expression.split()))
                    self.bindings.append((owner, key, binding, kind, dynamic, state.strip() == '0',
                                          match[2] if parent.definition else None))
                    if parent.definition and match[1]:
                        self.carriers.setdefault((file, parent.component, match[2]), f'{owner} {key}')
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
                    lookup = re.match(r'\s*Appearance\.resolve\(\s*(root\.theme-target|"[^"]+")', text[match.end():])
                    if lookup:
                        dynamic = lookup[1] == 'root.theme-target'
                        selector = self.classes[file, parent.component] if dynamic else lookup[1][1:-1]
                        lookups[parent.component, parent.owner, name] = selector, dynamic
                if name.startswith('accessible-') or name in SCOPE_BINDINGS:
                    continue
                value = ' '.join(expression.split())
                site = binding or Site(file, line, parent.element, name, value)
                if not binding and (operands := style_operands(expression, match[1])):
                    self.operand_sites.append((site, (file, parent.component), operands, parent.definition and match[1]))
                if match[1] and match[1] not in VISUAL_TYPES and mark != 'theme-group':
                    continue
                if not binding and (ref := re.fullmatch(r'(root|[A-Z][\w-]*)\.([\w-]+)', value)):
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
                    bridge_owner = parent.owner
                    if reference[1] == 'root':
                        bridge_owner = next(scope.owner for scope in stack if scope.component == parent.component)
                    bridge = (parent.component, bridge_owner, reference[2])
                    channel = name if parent.definition else None
                    consumers.append((bridge, entry.selector, line, prop, channel))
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
                                if option not in ('states', 'preview') or set(states.split(',')) - STATES.keys():
                                    raise ValueError(f'{file}:{line} invalid theme option {option}={states}')
                            del marks[line]
                        if element:
                            self.mounts.append((file, component, parent.owner, selector, kind, offset, line))
                        if definition or selector != parent.owner:
                            self.add(selector, file, line, component, options)
                        if definition:
                            self.components.setdefault(file, []).append(component)
                            self.classes[file, component] = selector
                            inherited = re.search(r'\binherits\s+([\w-]+)', definition[0])
                            supertype = inherited[1] if inherited else ''
                        scope = Scope(component, selector, kind, True, definition=bool(definition), offset=offset)
                        site = Site(file, line, kind, '', '')
                        self.sites.append(site)
                        self.entries[selector].sites.append(site)
                elif parent.ui and (ANIMATION.search(head)
                                    or re.search(r'\b(?:in|out|in-out)\s*$', head)
                                    or head.rstrip().endswith(':')):
                    # Animation members and conditional state bindings belong to their block.
                    # A duration for position cannot replace the duration of a background animation.
                    scope = Scope(parent.component, parent.owner, parent.element, True)
                stack.append(scope)
            elif event == '}':
                if len(stack) == 1:
                    raise ValueError(f'{file}:{line} unmatched closing brace')
                if parent.styles:
                    name, rule = next(iter(parent.styles.items()))
                    raise ValueError(f'{rule.location} @style field {name} has no binding in this block')
                stack.pop()
            boundary = offset + 1
        if marks:
            raise ValueError(f'{file}:{min(marks)} theme annotation did not match a declaration')
        if len(stack) != 1:
            raise ValueError(f'{file}: unbalanced Slint source')
        # Replace only the expression. File names and line numbers stay identical for diagnostics.
        pieces = []
        cursor = 0
        for start, stop, replacement in replacements:
            if start < cursor:
                raise ValueError(f'{file}: nested @style expressions are not supported')
            pieces.extend((text[cursor:start], replacement))
            cursor = stop
        self.expanded[file] = ''.join(pieces) + text[cursor:]
        for bridge, selector, line, prop, channel in consumers:
            resolved, dynamic = lookups.get(bridge, (None, False))
            if resolved != selector:
                raise ValueError(f'{file}:{line} @css for {selector} must read a style resolved for that selector')
            if dynamic:
                entry = self.entries[selector]
                entry.contextual.add(prop)
                entry.channels.setdefault(prop, {}).setdefault(channel, []).append(entry.properties[prop][1])

    def write_ui(self, directory):
        if directory.resolve() == ROOT:
            raise ValueError('Generated Slint must go in a separate build directory')
        for file, text in self.expanded.items():
            path = directory / file
            data = text.encode('utf-8')
            if not path.exists() or path.read_bytes() != data:
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_bytes(data)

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
    return str(sum(STATES[s] for s in set(states.split(',')) if s))


def header(inventory):
    def quote(value):
        return json.dumps(value, ensure_ascii=False)

    out = [
        '// Generated from Slint source by cmake/generate_theme_registry.py.',
        '#pragma once',
        '#include "core/theme/registry.h"',
        'namespace slidal::theme::generated {',
    ]
    entries = []
    for index, entry in enumerate(inventory.ordered()):
        properties = '{}'
        if entry.properties:
            properties = f'props_{index}'
            out.append(f'inline constexpr PropertySpec {properties}[] = {{')
            for name, (syntax, source, kind) in entry.properties.items():
                fields = [
                    quote(name),
                    quote(syntax),
                    quote(source),
                    f'Property::{kind}',
                    'true' if name in entry.contextual else 'false',
                    '0' if name in entry.static else mask(entry.states),
                ]
                out.append('    {' + ', '.join(fields) + '},')
            out.append('};')

        children = '{}'
        if entry.children:
            children = f'children_{index}'
            out.append(f'inline constexpr ChildSpec {children}[] = {{')
            for child, mode in sorted(entry.children):
                out.append(f'    {{{quote(child)}, ChildState::{mode}}},')
            out.append('};')

        fields = [
            quote(entry.selector),
            quote(entry.status),
            quote(f'{entry.file}:{entry.line}'),
            quote(entry.pick),
            quote(entry.pending_locations()),
            quote(entry.base),
            mask(entry.states),
            mask(entry.preview),
            properties,
            children,
        ]
        entries.append('    {' + ', '.join(fields) + '},')

    out.append('inline constexpr StateSpec states[] = {')
    out.extend(f'    {{"{name}", {bit}}},' for name, bit in STATES.items())
    out.append('};')
    out.append('inline constexpr TargetSpec entries[] = {')
    out.extend(entries)
    out.extend(['};', '}', ''])
    return '\n'.join(out)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--header', type=Path, required=True)
    parser.add_argument('--emit-ui', type=Path, help='write expanded Slint under BUILD_DIR/ui')
    args = parser.parse_args()
    inventory = Inventory()
    inventory.scan(ROOT / 'ui')
    if args.emit_ui:
        inventory.write_ui(args.emit_ui)
    args.header.write_text(header(inventory), encoding='utf-8')


if __name__ == '__main__':
    main()
