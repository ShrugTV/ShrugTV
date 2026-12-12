#!/usr/bin/env python3
"""Generates the data of the settings' "Changes" page from docs/changelog.md (P29, settings.md 9).

  python tools/gen_changelog.py           writes assets/changelog.md
  python tools/gen_changelog.py --check   exit 1 if assets/changelog.md does not match docs/changelog.md

Only the version sections (## x.y.z - date) with their subsections are taken over; "Internal", empty sections and
"Unreleased" are left out (the rules of the Android app's tools/changelog_app.py). The app reads the result with
src/screens/infopages/infopages.c (Changelog.read) and shows one card per version.
"""
import os
import re
import sys

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SOURCE = os.path.join(REPO, 'docs', 'changelog.md')
TARGET = os.path.join(REPO, 'assets', 'changelog.md')

HEADER = '<!-- Generated from docs/changelog.md by tools/gen_changelog.py; do not edit by hand. -->\n'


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
    new_text = generate(open(SOURCE, encoding='utf-8').read())
    if '--check' in sys.argv:
        old = open(TARGET, encoding='utf-8').read() if os.path.exists(TARGET) else ''
        if old != new_text:
            print('assets/changelog.md does not match docs/changelog.md: run python tools/gen_changelog.py')
            return 1
        return 0
    with open(TARGET, 'w', encoding='utf-8', newline='\n') as f:
        f.write(new_text)
    print('written:', os.path.relpath(TARGET, REPO))
    return 0


if __name__ == '__main__':
    sys.exit(main())
