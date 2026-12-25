"""Public stdio checks on the isolated Sway desktop."""
import json
import os
from pathlib import Path
import struct
import subprocess
import sys
import time


def start(*args):
    return subprocess.Popen([sys.argv[1], '--tailcat-stdio', *args],
                            stdin=subprocess.PIPE, stdout=subprocess.PIPE)


def read(host):
    size, = struct.unpack('>I', host.stdout.read(4))
    data = host.stdout.read(size)
    if data[0] == 2:
        return {'t': 'video', 'epoch': struct.unpack_from('>I', data, 1)[0]}
    assert data[0] == 1
    return json.loads(data[1:])


if sys.argv[2] == 'missing':
    with start() as host:
        message = read(host)
        assert message == {'t': 'error', 'code': 'session_failed'}, message
    print('PASS missing lock notifier refused before bridge')


def rpc(host, seq, op, **body):
    request = dict(t='rpc', id=seq, op=op)
    if body:
        request['body'] = body
    data = b'\1' + json.dumps(request).encode()
    host.stdin.write(struct.pack('>I', len(data)) + data)
    host.stdin.flush()
    return read(host)


if sys.argv[2] == 'sticky':
    Path('/work/lock-next').touch()
    locked = {'t': 'error', 'code': 'session_locked'}
    with start() as host:
        assert read(host) == locked
    with start() as host:
        assert read(host)['t'] == 'bridge'
        Path('/work/lock-next').touch()
        result = rpc(host, 1, 'select', displayID='HEADLESS-1')
        assert result == locked, result
    print('PASS transient guard and capture locks revoke sharing')


if sys.argv[2] == 'capacity':
    def outputs():
        listed = json.loads(subprocess.check_output(['swaymsg', '-t', 'get_outputs', '-r']))
        # Disabled Sway outputs remain in IPC but have no wl_output global.
        return {output['name'] for output in listed if output['active']}

    while len(outputs()) < 16:
        subprocess.run(['swaymsg', '-q', 'create_output'], check=True)
    with start() as host:
        assert read(host)['t'] == 'bridge'
        status = rpc(host, 1, 'status')
        assert len(status['body']['displays']) == 16, status
        wide = rpc(host, 2, 'create', width=2**32 + 800, height=600, hiDPI=False)
        assert wide['body']['code'] == 'output_invalid', wide
        created = rpc(host, 3, 'create', width=800, height=600, hiDPI=False)
        assert created['body']['code'] == 'display_limit', created
        assert len(outputs()) == 16
    before = outputs()
    subprocess.run(['swaymsg', '-q', 'create_output'], check=True)
    pin, = outputs() - before
    for args in [[], ['--display', pin]]:
        with start(*args) as host:
            assert read(host)['t'] == 'bridge'
            status = rpc(host, 1, 'status')
            assert status['status'] == 503 and status['body']['code'] == 'display_limit', status
            selected = rpc(host, 2, 'select', displayID=pin)
            assert selected['body']['error'].startswith('Could not switch display. Too many displays')
    print('PASS display limit, creation refusal and pinned overflow')


def fail_capture(host, fault):
    assert read(host)['t'] == 'bridge'
    selected = rpc(host, 1, 'select', displayID='HEADLESS-2')
    assert selected['status'] == 200, selected
    epoch = selected['body']['epoch']
    assert read(host) == {'t': 'video', 'epoch': epoch}
    Path('/work/fail-capture').touch()
    paused = Path('/work/paused')
    for _ in range(500):
        if paused.exists():
            break
        time.sleep(.005)
    assert paused.exists()
    try:
        if fault == 'remove':
            subprocess.run(['swaymsg', '-q', 'output', 'HEADLESS-2', 'disable'], check=True)
        elif fault == 'inventory':
            Path('/work/fail-inventory').touch()
    finally:
        paused.unlink()
    message = read(host)
    while message['t'] == 'video':
        message = read(host)
    return epoch, message


if sys.argv[2] == 'loss':
    os.environ['LD_PRELOAD'] += ':/work/fault.so'
    with start() as host:
        _, message = fail_capture(host, 'present')
        assert message == {'t': 'error', 'code': 'capture_failed'}, message
        assert host.wait(2) == 1
    with start('--control') as host:
        _, message = fail_capture(host, 'inventory')
        assert message == {'t': 'display_lost', 'error': 'Could not read displays'}, message
        assert rpc(host, 2, 'status')['status'] == 200
    with start() as host:
        epoch, message = fail_capture(host, 'remove')
        assert message == {'t': 'display_lost'}, message
        status = rpc(host, 2, 'status')['body']
        assert 'sessionID' not in status and 'displayID' not in status, status
        assert [d['id'] for d in status['displays']] == ['HEADLESS-1'], status
        resumed = rpc(host, 3, 'select', displayID='HEADLESS-1')
        assert resumed['body']['epoch'] > epoch, resumed
        assert read(host) == {'t': 'video', 'epoch': resumed['body']['epoch']}
    subprocess.run(['swaymsg', '-q', 'output', 'HEADLESS-2', 'enable'], check=True)
    print('PASS early capture failure, inventory failure and verified removal with reselection')
