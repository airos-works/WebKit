#!/usr/bin/env python3
"""Embed the pinned PDF.js resources for the native Haiku resource loader."""
import argparse
import json
import pathlib
import re
import zlib

parser = argparse.ArgumentParser()
parser.add_argument('--pdfjs', type=pathlib.Path, required=True)
parser.add_argument('--extras', type=pathlib.Path, required=True)
parser.add_argument('--output', type=pathlib.Path, required=True)
args = parser.parse_args()

manifest = (args.pdfjs / 'PdfJSFiles.cmake').read_text()
paths = re.findall(r'\$\{THIRDPARTY_DIR\}/pdfjs/([^\s)]+)', manifest)
if not paths or len(paths) != len(set(paths)):
    raise SystemExit('Invalid PDF.js resource manifest')
resources = {f'/{path}': (args.pdfjs / path).read_bytes() for path in paths}
for name in ['configuration.js', 'content-script.js', 'style.css']:
    resources['/extras/haiku/' + name] = (args.extras / name).read_bytes()
# Install settings before the viewer module initializes. This customization
# stays outside the vendored upstream distribution and is checked at build time.
viewer = resources['/web/viewer.html'].decode()
if viewer.count('<head>') != 1:
    raise SystemExit('PDF.js viewer head changed')
resources['/web/viewer.html'] = viewer.replace('<head>',
    '<head>\n<script src="../extras/haiku/configuration.js"></script>', 1).encode()
mime = {'.mjs': 'text/javascript', '.js': 'text/javascript', '.css': 'text/css',
        '.html': 'text/html', '.json': 'application/json', '.svg': 'image/svg+xml',
        '.png': 'image/png', '.gif': 'image/gif', '.ttf': 'font/ttf', '.pfb': 'application/x-font-type1',
        '.ftl': 'text/plain', '.wasm': 'application/wasm'}
lines = ['// Generated; do not edit.', '#include "config.h"', '#include "PDFJSResourcesHaiku.h"',
         '#include <algorithm>', '#include <iterator>', 'namespace WebCore {', 'namespace {']
entries = []
for index, (path, data) in enumerate(sorted(resources.items())):
    if not data or len(data) > 16000000:
        raise SystemExit('Unexpected PDF.js resource size: ' + path)
    packed = zlib.compress(data, 9)
    lines.append(f'static const unsigned char resource{index}[] = {{')
    for start in range(0, len(packed), 24):
        lines.append(','.join(str(byte) for byte in packed[start:start + 24]) + ',')
    lines.append('};')
    media_type = mime.get(pathlib.Path(path).suffix, 'application/octet-stream')
    entries.append(f'{{ {json.dumps(path)}, {json.dumps(media_type)}, resource{index}, sizeof(resource{index}), {len(data)} }},')
lines += ['static const PDFJSResourceHaiku resources[] = {', *entries, '};', '}',
          'const PDFJSResourceHaiku* findPDFJSResourceHaiku(std::string_view path) {',
          '    auto* item = std::lower_bound(std::begin(resources), std::end(resources), path,',
          '        [](const auto& resource, auto name) { return resource.path < name; });',
          '    return item != std::end(resources) && item->path == path ? item : nullptr;', '}', '}']
args.output.parent.mkdir(parents=True, exist_ok=True)
args.output.write_text('\n'.join(lines) + '\n')
