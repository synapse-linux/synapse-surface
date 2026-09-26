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
    'schema': 'synapse.surface.provider/v1', 'kind': 'terminal',
    'id': 'herdr', 'desktopId': 'org.synapse.Surface.Herdr',
    'argv': ['/usr/bin/herdr'],
}, 'The shipped provider must invoke the pinned Herdr launch/attach CLI directly'

with tempfile.TemporaryDirectory(prefix='surface-provider-') as temporary:
    root = Path(temporary)
    runtime = root / 'runtime'
    runtime.mkdir(mode=0o700)
    config = root / 'provider.json'
    env = {**os.environ, 'XDG_RUNTIME_DIR': str(runtime),
           'SYNAPSE_SURFACE_RUNTIME_DIR': str(runtime / 'surface'),
           'SYNAPSE_SURFACE_PROVIDER': str(config)}

    def status(value, valid, mode=0o600):
        config.write_text(json.dumps(value))
        config.chmod(mode)
        result = subprocess.run([str(binary), 'status', '--format', 'json'],
                                env=env, capture_output=True, timeout=5)
        if valid:
            assert result.returncode == 0, result.stderr.decode()
            doc = json.loads(result.stdout)
            assert doc['provider'] == 'herdr'
            assert doc['desktopId'] == provider['desktopId']
            assert doc['state'] == 'hidden' and doc['action'] == 'status'
        else:
            assert result.returncode != 0, value
            assert not result.stdout, 'Invalid configuration must not emit success JSON'

    status(provider, True)
    for patch in ({'schema': 'synapse.surface.provider/v2'}, {'kind': 'shell'},
                  {'argv': []}, {'argv': ['herdr']}, {'argv': ['/usr/bin/herdr'] * 9},
                  {'argv': ['/usr/bin/herdr', 'x' * 513]}, {'argv': ['/usr/bin/herdr', 3]},
                  {'id': 'bad;command'}, {'desktopId': 'bad/identity'}):
        status({**provider, **patch}, False)
    status(provider, False, 0o622)
    status(provider, True)
    # Reporting provider configuration must never start a host or contact Herdr.
    assert not (runtime / 'surface/control.sock').exists()

print('synapse-surface provider contract: PASS (configuration only; no native readiness claim)')
