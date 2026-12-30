#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Offline declarative-provider contract; does not launch a GUI or a provider."""
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile

binary = Path(sys.argv[1]).resolve()
source = Path(__file__).resolve().parents[1]
provider = json.loads((source / 'data/provider.json').read_text())
assert provider == {
    'schema': 'synapse.surface.provider/v1',
    'kind': 'window',
    'id': 'herdr-app',
    'desktopId': 'herdr-app.desktop',
    'windowClass': 'herdr-app',
    'argv': ['/usr/bin/synapse-herdr'],
}, 'The shipped provider must invoke the native herdr-app window launcher directly'

with tempfile.TemporaryDirectory(prefix='surface-provider-') as temporary:
    root = Path(temporary)
    runtime = root / 'runtime'
    runtime.mkdir(mode=0o700)
    config = root / 'provider.json'
    env = {**os.environ, 'XDG_RUNTIME_DIR': str(runtime),
           'SYNAPSE_SURFACE_RUNTIME_DIR': str(runtime / 'surface'),
           'SYNAPSE_SURFACE_PROVIDER': str(config)}

    def status(value, valid, mode=0o600, expected_id='herdr-app'):
        config.write_text(json.dumps(value))
        config.chmod(mode)
        result = subprocess.run([str(binary), 'status', '--format', 'json'],
                                env=env, capture_output=True, timeout=5)
        if valid:
            assert result.returncode == 0, result.stderr.decode()
            doc = json.loads(result.stdout)
            assert doc['provider'] == expected_id
            assert doc['desktopId'] == value['desktopId']
            assert doc['state'] == 'hidden' and doc['action'] == 'status'
        else:
            assert result.returncode != 0, value
            assert not result.stdout, 'Invalid configuration must not emit success JSON'

    status(provider, True)
    # Terminal provider kind also remains supported.
    term_provider = {
        'schema': 'synapse.surface.provider/v1',
        'kind': 'terminal',
        'id': 'term-provider',
        'desktopId': 'org.synapse.Term',
        'argv': ['/usr/bin/foot'],
    }
    status(term_provider, True, expected_id='term-provider')

    for patch in ({'schema': 'synapse.surface.provider/v2'},
                  {'kind': 'shell'},
                  {'windowClass': ''},
                  {'windowClass': 'bad;class'},
                  {'argv': []},
                  {'argv': ['synapse-herdr']},
                  {'argv': ['/usr/bin/synapse-herdr'] * 9},
                  {'argv': ['/usr/bin/synapse-herdr', 'x' * 513]},
                  {'argv': ['/usr/bin/synapse-herdr', 3]},
                  {'id': 'bad;command'},
                  {'desktopId': 'bad/identity'}):
        status({**provider, **patch}, False)
    no_cls = dict(provider)
    del no_cls['windowClass']
    status(no_cls, False)
    status(provider, False, 0o622)
    status(provider, True)
    assert not (runtime / 'surface/control.sock').exists()

print('synapse-surface provider contract: PASS (terminal + window provider schema validated)')
