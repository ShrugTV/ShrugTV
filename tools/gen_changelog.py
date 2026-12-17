#!/usr/bin/env python3
"""Generates the data of the settings' "Changes" page (P29, settings.md 9).

  python tools/gen_changelog.py           writes assets/changelog.md
  python tools/gen_changelog.py --check   exit 1 if assets/changelog.md does not match its source

Source: in this repository the user-facing changelog of both editions, publish/changelog.md followed by the 2.x
releases of the Kotlin app (publish/changelog_2x.md); tools/publish.py writes exactly that text as docs/changelog.md of
the public tree, where there is no publish/ and docs/changelog.md is the source. So both editions show the same page
; the private docs/changelog.md is the developer log and not shown.

Only the version sections (## x.y.z - date) with their subsections are taken over; "Internal", empty sections and
"Unreleased" are left out (the rules of the Android app's tools/changelog_app.py). The app reads the result with
src/screens/infopages/infopages.c (Changelog.read) and shows one card per version.
"""
import os
import re
import sys

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
TARGET = os.path.join(REPO, 'assets', 'changelog.md')

HEADER = '<!-- Generated from the changelog by tools/gen_changelog.py; do not edit by hand. -->\n'
TITLE = '# Changelog\n\nAll notable changes of ShrugTV, newest first. Versions follow [SemVer](https://semver.org).\n\n'


def compose_text(own, history):
    """publish/changelog.md (own) and the 2.x releases (history) as one changelog."""
    return TITLE + own.strip() + '\n\n' + history


def compose(repo=REPO):
    """The user-facing changelog: publish/changelog.md and the 2.x history where publish/ exists, else docs/changelog.md."""
    pub = os.path.join(repo, 'publish')
    if not os.path.exists(os.path.join(pub, 'changelog.md')):
        with open(os.path.join(repo, 'docs', 'changelog.md'), encoding='utf-8') as f:
            return f.read()
    with open(os.path.join(pub, 'changelog.md'), encoding='utf-8') as f:
        own = f.read()
    with open(os.path.join(pub, 'changelog_2x.md'), encoding='utf-8') as f:
        return compose_text(own, f.read())


def generate(text):
    output, version, section, items, item = [], None, None, [], None

    def close_item():
        nonlocal item
        if item is not None:
            items.append(item)
            item = None

    def close_section():
        nonlocal items
        close_item()
        if version and section and section != 'Internal' and items:
            output.append('\n### %s\n%s' % (section, ''.join('- %s\n' % p for p in items)))
        items = []

    for line in text.splitlines():
        if line.startswith('## '):
            close_section()
            title = line[3:].strip()
            version = title if re.match(r'\d+\.\d+\.\d+', title) else None
            section = None
            if version:
                output.append('\n## %s\n' % version)
        elif line.startswith('### '):
            close_section()
            section = line[4:].strip()
        elif line.startswith('- '):
            close_item()
            item = line[2:].strip()
        elif line.startswith('  ') and item is not None:
            item += ' ' + line.strip()
        else:
            close_item()
    close_section()
    return HEADER + ''.join(output)


def main():
    new_text = generate(compose())
    if '--check' in sys.argv:
        old = open(TARGET, encoding='utf-8').read() if os.path.exists(TARGET) else ''
        if old != new_text:
            print('assets/changelog.md does not match the changelog: run python tools/gen_changelog.py')
            return 1
        return 0
    with open(TARGET, 'w', encoding='utf-8', newline='\n') as f:
        f.write(new_text)
    print('written:', os.path.relpath(TARGET, REPO))
    return 0


if __name__ == '__main__':
    sys.exit(main())
